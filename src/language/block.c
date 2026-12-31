/* The blocks sources declare: what each declaration says and the rules it
 * follows without a host (§3.10.5, §3.16): identity, parameters, slots, one
 * prototype per guid. Where blocks are and what names mean is scope.c;
 * closedness and recursion are block_graph.c, checked before the defaults
 * of a block with identity are evaluated, so that what they may use is
 * already known to be the block's own. */
#include "block.h"

#include "block_graph.h"
#include "../model/behavior_flags.h"
#include "../model/parameter_types.h"

#include <math.h>
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

typedef struct declaring {
    nmf_static_t *st;
    nmf_static_scope_t *globals; /* One scope of constants per source. */
    const nmf_sources_t *sources;
    nmf_blocks_t *blocks;
} declaring_t;

#define fail(d, span, ...) nmf_static_fail((d)->st, (span), __VA_ARGS__)

static const nmf_ast_root_t *root_of(const nmf_block_t *block)
{
    return block->declaration->root;
}


/* The type a name means from a scope of the block: one declared there or
 * around it, or at the top level its qualifier names; NULL for the host's of
 * a name written alone. False after a diagnostic: a qualified name that
 * names nothing. */
static bool declared(declaring_t *d, size_t scope, nmf_ast_type_ref_t type,
                     const nmf_extern_type_t **out)
{
    return nmf_extern_types_require(d->st, &d->blocks->types, &d->blocks->scopes, scope, type,
                                    out);
}

/* A type that names a class refers to its objects: a declared one has a
 * class (the language's types are values); the host's is checked where
 * the host is known. */
static bool names_a_class(declaring_t *d, const nmf_extern_type_t *type, nmf_text_t name,
                          nmf_span_t span, const char *what)
{
    if (!type || type->info.object_class)
        return true;
    fail(d, span, "%s; '%s' is a value type", what, name.data);
    return false;
}

/* The class the original registers under a name: a member of Registered
 * Class, which lists every class an engine registers; 0 for none. */
static int registered_class(const declaring_t *d, nmf_text_t name)
{
    const nmf_extern_types_t *types = &d->blocks->types;
    for (size_t i = 0; i < types->count; i++) {
        const nmf_extern_type_t *t = &types->items[i];
        if (!nmf_guid_equal(t->guid, NMF_GUID_REGISTERED_CLASS))
            continue;
        for (size_t k = 0; t->members && k < t->info.members; k++)
            if (t->members[k].name && nmf_text_is(name, t->members[k].name))
                return t->members[k].value;
    }
    return 0;
}
/* A declared type that refers to objects of a class; NULL for none. */
static const nmf_extern_type_t *type_of_class(const declaring_t *d, int class_id)
{
    const nmf_extern_types_t *types = &d->blocks->types;
    for (size_t i = 0; i < types->count; i++)
        if (types->items[i].info.object_class == class_id)
            return &types->items[i];
    return NULL;
}

/* ---- Identity and flags ------------------------------------------------ */

typedef struct word {
    const char *text;
    uint32_t flag;
} word_t;

/* The words of one attribute (nmf_behavior_flag_words); the last has no
 * text. False when memory runs out. */
static bool words_of(declaring_t *d, const char *key, word_t **out)
{
    size_t n = 0;
    for (size_t i = 0; nmf_behavior_flag_words[i].key; i++)
        n += !strcmp(nmf_behavior_flag_words[i].key, key);
    word_t *words = nmf_static_alloc(d->st, (n + 1) * sizeof(*words));
    if (!words)
        return false;
    n = 0;
    for (size_t i = 0; nmf_behavior_flag_words[i].key; i++)
        if (!strcmp(nmf_behavior_flag_words[i].key, key))
            words[n++] = (word_t){nmf_behavior_flag_words[i].word, nmf_behavior_flag_words[i].flag};
    words[n] = (word_t){NULL, 0};
    *out = words;
    return true;
}

/* The words an attribute takes, as a diagnostic lists them. */
static void listing(nmf_buffer_t *b, const word_t *words)
{
    for (size_t i = 0; words[i].text; i++)
        nmf_printf(b, "%s\"%s\"", !i ? "" : words[i + 1].text ? ", " : " and ", words[i].text);
}

/* `variable`, `creates`, `messages` or `editor`: a list of one or more of
 * its words, each written once. */
static bool flag_set(declaring_t *d, const nmf_ast_attribute_t *a, const word_t *words,
                     uint32_t *flags)
{
    const nmf_ast_value_t *v = a->value;
    const char *key = a->name.text.data;
    nmf_buffer_t b = {0};
    listing(&b, words);
    const char *list = b.data ? b.data : "";
    bool ok = v->kind == NMF_VALUE_ARRAY && v->as.array.count;
    if (!ok)
        fail(d, v->span, "The attribute '%s' lists one or more of %s", key, list);
    uint32_t seen = 0;
    for (size_t i = 0; ok && i < v->as.array.count; i++) {
        const nmf_ast_value_t *item = v->as.array.items[i];
        size_t w = 0;
        while (item->kind == NMF_VALUE_STRING && words[w].text &&
               !nmf_text_is(item->as.text, words[w].text))
            w++;
        if (item->kind != NMF_VALUE_STRING || !words[w].text) {
            fail(d, item->span, "The attribute '%s' takes %s", key, list);
            ok = false;
        } else if (seen & words[w].flag) {
            fail(d, item->span, "\"%s\" is listed twice in '%s'", words[w].text, key);
            ok = false;
        } else
            seen |= words[w].flag;
    }
    free(b.data);
    *flags |= seen;
    return ok && !b.failed;
}

/* What only an extern block may write, and why a block with a body does not. */
static const struct {
    const char *key;
    const char *reason;
} external_only[] = {
    {"variable", "has the slots its body is written with"},
    {"creates", "does not change its slots while it runs"},
    {"messages", "sends and receives what its body says"},
    {"editor", "has no dialog of native code"},
    {"active", "starts when its body is started"},
    {"name", "is known by the name it is declared with"},
    {"host_effects", "has the effects its body is written with"},
    {"cancel_inputs", "cancels what its body says"},
};

static bool identity(declaring_t *d, nmf_block_t *block)
{
    const nmf_ast_root_t *root = root_of(block);
    const char *name = root->name.text.data;
    for (size_t i = 0; !block->info.external && i < sizeof(external_only) / sizeof(*external_only);
         i++) {
        const nmf_ast_attribute_t *a = nmf_ast_attribute(root, external_only[i].key);
        if (a) {
            fail(d, a->name.span, "A block definition %s; '%s' is written only on an extern block",
                 external_only[i].reason, external_only[i].key);
            return false;
        }
    }
    const nmf_ast_attribute_t *guid = nmf_ast_attribute(root, "guid"), *version = nmf_ast_attribute(root, "version");
    if (!guid && !version && !block->info.external) {
        /* A block without identity: no prototype, nothing a prototype has. */
        const nmf_ast_attribute_t *cls = nmf_ast_attribute(root, "compatible_class");
        if (cls) {
            fail(d, cls->name.span, "A block without identity is no prototype; "
                                    "'compatible_class' is written only on a block with identity");
            return false;
        }
        return true;
    }
    if (!guid || !version) {
        fail(d, root->name.span,
             "Block '%s' has no '%s'; a block's identity is written "
             "'@[guid: guid\"XXXXXXXX-XXXXXXXX\", version: N]'",
             name, guid ? "version" : "guid");
        return false;
    }
    if (!nmf_ast_guid(guid->value, &block->info.guid)) {
        fail(d, guid->value->span, "The attribute 'guid' is written guid\"XXXXXXXX-XXXXXXXX\"");
        return false;
    }
    if (!block->info.guid.d1 && !block->info.guid.d2) {
        fail(d, guid->value->span, "A block's guid cannot be zero");
        return false;
    }
    if (version->value->kind != NMF_VALUE_UNSIGNED ||
        version->value->as.unsigned_integer > UINT32_MAX) {
        fail(d, version->value->span, "The attribute 'version' is an unsigned 32-bit integer");
        return false;
    }
    block->info.version = (uint32_t)version->value->as.unsigned_integer;
    block->info.identity = true;

    const nmf_ast_attribute_t *cls = nmf_ast_attribute(root, "compatible_class");
    const nmf_extern_type_t *named = NULL;
    if (cls && !declared(d, block->declaration->scope, cls->value->as.type, &named))
        return false;
    nmf_ast_type_ref_t written = cls ? cls->value->as.type : (nmf_ast_type_ref_t){0};
    int registered =
        cls && !named && !written.qualifier.text.data ? registered_class(d, written.name.text) : 0;
    if (registered) {
        /* A class by the name the original registers it under, which no
         * type refers to: Grid, whose behaviors' targets are 3D Entities. */
        const nmf_extern_type_t *other = type_of_class(d, registered);
        if (other) {
            fail(d, cls->value->span,
                 "Type '%s' refers to objects of class '%s'; 'compatible_class' names it",
                 other->name, written.name.text.data);
            return false;
        }
        block->info.compatible_class = written.name.text.data;
        block->info.compatible_declared = NULL;
        block->info.compatible_class_id = registered;
    } else if (cls) {
        if (block->info.target) {
            fail(d, cls->name.span,
                 "Block '%s' has a target, whose type is its compatible class; "
                 "'compatible_class' is not written",
                 name);
            return false;
        }
        nmf_ast_name_t type = cls->value->as.type.name;
        block->info.compatible_class = type.text.data;
        if (!declared(d, block->declaration->scope, cls->value->as.type,
                      &block->info.compatible_declared) ||
            !names_a_class(d, block->info.compatible_declared, type.text, cls->value->span,
                           "The attribute 'compatible_class' names a type that refers to objects"))
            return false;
    }
    static const char *const keys[] = {"variable", "creates", "messages", "editor"};
    for (size_t i = 0; i < sizeof(keys) / sizeof(*keys); i++) {
        const nmf_ast_attribute_t *a = nmf_ast_attribute(root, keys[i]);
        word_t *words;
        if (a && (!words_of(d, keys[i], &words) || !flag_set(d, a, words, &block->info.flags)))
            return false;
    }
    const nmf_ast_attribute_t *active = nmf_ast_attribute(root, "active");
    if (active) {
        if (active->value->kind != NMF_VALUE_BOOL || !active->value->as.boolean) {
            fail(d, active->value->span,
                 "The attribute 'active' is written 'active: true'; leaving it out is false");
            return false;
        }
        block->info.flags |= NMF_BEHAVIOR_ACTIVE;
    }
    const nmf_ast_attribute_t *host = nmf_ast_attribute(root, "name");
    if (host) {
        if (host->value->kind != NMF_VALUE_STRING) {
            fail(d, host->value->span,
                 "The attribute 'name' is the host's name for the block, a string");
            return false;
        }
        if (nmf_text_is(host->value->as.text, name)) {
            fail(d, host->value->span,
                 "The attribute 'name' is written only when the host's name is not '%s'", name);
            return false;
        }
        block->info.host_name = host->value->as.text.data;
    }
    return true;
}

/* Compile-time parameters: only a block without identity has them, as
 * values the language can fold. */
static bool parameters(declaring_t *d, nmf_block_t *block)
{
    const nmf_ast_root_t *root = root_of(block);
    size_t count = root->as.block.parameter_count;
    if (!count)
        return true;
    const nmf_ast_parameter_t *first = &root->as.block.parameters[0];
    if (block->info.external) {
        fail(d, first->name.span, "An extern block takes no compile-time parameters");
        return false;
    }
    if (block->info.identity && !(count == 1 && first->dependency &&
                                  first->dependency->kind == NMF_DEP_HOST)) {
        fail(d, first->name.span,
             "A block with identity takes no compile-time parameters: its contract cannot "
             "depend on them");
        return false;
    }
    nmf_set_t names = {.same = nmf_set_same_text};
    bool ok = true;
    for (size_t i = 0; ok && i < count; i++) {
        const nmf_ast_parameter_t *parameter = &root->as.block.parameters[i];
        nmf_text_t type = parameter->type.text;
        const void *there =
            nmf_set_add(&names, nmf_hash_text(parameter->name.text), &parameter->name.text);
        if (!there) {
            nmf_static_out_of_memory(d->st);
            ok = false;
        } else if (there != &parameter->name.text) {
            fail(d, parameter->name.span, "Parameter '%s' is declared twice",
                 parameter->name.text.data);
            ok = false;
        } else if (parameter->dependency) {
            continue; /* Checked against the caller, never a static default. */
        } else if (!nmf_text_is(type, "int") && !nmf_text_is(type, "bool") &&
                   !nmf_text_is(type, "str") && !nmf_text_is(type, "string") && !nmf_text_is(type, "time") &&
                   !((!block->behavior || root->as.block.specialized) && nmf_text_is(type, "float")) &&
                   !(block->behavior && nmf_text_is(type, "Entity3D"))) {
            fail(d, parameter->type.span, "A block parameter is int, bool, string or time, or "
                                          "Entity3D for a block with registers or handlers");
            ok = false;
        }
    }
    nmf_set_release(&names);
    return ok;
}

/* ---- Slots ------------------------------------------------------------- */

typedef enum slot_role { NOT_A_SLOT, A_SLOT, THE_TARGET } slot_role_t;

/* A slot the block has only for some values of a setting is not part of its
 * prototype: a node made from it adds the slot (conditional_slots). */
static slot_role_t slot_of(const nmf_ast_item_t *v, nmf_slot_kind_t *kind, bool *setting)
{
    if (v->kind != NMF_ITEM_PORT || v->as.port.when.text.data)
        return NOT_A_SLOT;
    *setting = false;
    switch (v->as.port.lane) {
    case NMF_PORT_IN:
        *kind = v->as.port.pulse ? NMF_SLOT_PULSE_IN : NMF_SLOT_IN;
        return A_SLOT;
    case NMF_PORT_OUT:
        *kind = v->as.port.pulse ? NMF_SLOT_PULSE_OUT : NMF_SLOT_OUT;
        return A_SLOT;
    case NMF_PORT_LOCAL:
        *kind = NMF_SLOT_LOCAL;
        return A_SLOT;
    case NMF_PORT_SETTING:
        *kind = NMF_SLOT_LOCAL;
        *setting = true;
        return A_SLOT;
    case NMF_PORT_TARGET:
        return THE_TARGET;
    }
    return NOT_A_SLOT;
}

/* The slots as written: their kinds, names, types and settings, and the
 * target. */
static bool slot_shape(declaring_t *d, nmf_block_t *block)
{
    nmf_ast_items_t items = root_of(block)->as.block.items;
    const nmf_ast_item_t *target = NULL;
    for (size_t i = 0; i < items.count; i++) {
        nmf_slot_kind_t kind;
        bool setting;
        slot_role_t role = slot_of(items.data[i], &kind, &setting);
        if (role == A_SLOT)
            block->info.slots[kind]++;
        else if (role == THE_TARGET && target) {
            fail(d, items.data[i]->span, "Block '%s' has more than one target", block->info.name);
            return false;
        } else if (role == THE_TARGET)
            target = items.data[i];
    }
    for (size_t kind = 0; kind < NMF_SLOT_KINDS; kind++) {
        size_t count = block->info.slots[kind];
        block->slots[kind] = nmf_static_alloc(d->st, count * sizeof(nmf_block_slot_t));
        block->defaults[kind] = nmf_static_alloc(d->st, count * sizeof(nmf_ast_expr_t *));
        if (!block->slots[kind] || !block->defaults[kind])
            return false;
    }
    size_t filled[NMF_SLOT_KINDS] = {0};
    for (size_t i = 0; i < items.count; i++) {
        const nmf_ast_item_t *v = items.data[i];
        nmf_slot_kind_t kind;
        bool setting;
        if (slot_of(v, &kind, &setting) != A_SLOT)
            continue;
        nmf_block_slot_t *slot = &block->slots[kind][filled[kind]++];
        *slot = (nmf_block_slot_t){.name = v->as.port.name.text.data, .setting = setting};
        if (!v->as.port.pulse) {
            slot->type = v->as.port.type.name.text.data;
            if (!declared(d, block->declaration->body, v->as.port.type, &slot->declared))
                return false;
        }
    }
    /* A target makes a block targetable, and its type names the class. */
    if (target) {
        block->info.flags |= NMF_BEHAVIOR_TARGETABLE;
        block->info.target = target->as.port.name.text.data;
        block->info.compatible_class = target->as.port.type.name.text.data;
        if (!declared(d, block->declaration->body, target->as.port.type,
                      &block->info.compatible_declared))
            return false;
        block->info.target_type = block->info.compatible_class;
        block->info.target_declared = block->info.compatible_declared;
    }
    return true;
}

/* What every block's slots follow: a definition's slots have one name each,
 * like the ports of a graph, and a target refers to an object that is set
 * where a node is made. */
static bool slot_rules(declaring_t *d, nmf_block_t *block)
{
    nmf_ast_items_t items = root_of(block)->as.block.items;
    nmf_set_t names = {.same = nmf_set_same_text};
    bool ok = true;
    for (size_t i = 0; ok && i < items.count; i++) {
        const nmf_ast_item_t *v = items.data[i];
        nmf_slot_kind_t kind;
        bool setting;
        slot_role_t role = slot_of(v, &kind, &setting);
        if (role == NOT_A_SLOT)
            continue;
        if (!block->info.external) {
            const nmf_text_t *name = &v->as.port.name.text;
            const void *there = nmf_set_add(&names, nmf_hash_text(*name), name);
            if (!there)
                nmf_static_out_of_memory(d->st);
            else if (there != name)
                fail(d, v->as.port.name.span, "'%s' is declared twice in this block", name->data);
            ok = there == name;
        }
        if (ok && role == THE_TARGET &&
            !names_a_class(d, block->info.compatible_declared, v->as.port.type.name.text,
                           v->as.port.type.name.span, "A target refers to an object"))
            ok = false;
        else if (ok && role == THE_TARGET && v->as.port.value) {
            fail(d, v->as.port.value->span,
                 "A block's target has no default; what it targets is set where a node is made");
            ok = false;
        }
    }
    nmf_set_release(&names);
    return ok;
}

/* A number a static value writes, and whether it is written as an integer. */
static bool number_of(const nmf_ast_expr_t *e, double *real, int64_t *integer, bool *exact)
{
    const nmf_ast_value_t *v = e && e->kind == NMF_EXPR_VALUE ? e->as.value : NULL;
    if (!v)
        return false;
    *exact = v->kind != NMF_VALUE_REAL;
    if (v->kind == NMF_VALUE_UNSIGNED && v->as.unsigned_integer <= INT64_MAX)
        *integer = (int64_t)v->as.unsigned_integer;
    else if (v->kind == NMF_VALUE_SIGNED)
        *integer = v->as.signed_integer;
    else if (v->kind == NMF_VALUE_REAL)
        return nmf_static_number(e, real);
    else
        return false;
    if (*exact)
        *real = (double)*integer;
    return true;
}

static bool found_saved(const nmf_ast_expr_t *e, void *user)
{
    (void)user;
    return nmf_ast_names_saved(e);
}

/* A default of a type the language has a word for has a value of that type;
 * those of the host's types are checked against the host. */
static bool typed_default(declaring_t *d, nmf_text_t type, const nmf_ast_expr_t *value,
                          nmf_span_t span)
{
    int64_t n;
    bool b, exact;
    nmf_text_t s;
    double x = NAN;
    if (nmf_text_is(type, "int") &&
        !(nmf_static_int(value, &n) && n >= INT32_MIN && n <= INT32_MAX)) {
        fail(d, span, "A default of type int is an integer of 32 bits");
        return false;
    }
    if (nmf_text_is(type, "bool") && !nmf_static_bool(value, &b)) {
        fail(d, span, "A default of type bool is true or false");
        return false;
    }
    if ((nmf_text_is(type, "str") || nmf_text_is(type, "string")) && !nmf_static_string(value, &s)) {
        fail(d, span, "A default of type str is a string");
        return false;
    }
    if (nmf_text_is(type, "float") && !(number_of(value, &x, &n, &exact) && isfinite((float)x))) {
        fail(d, span, "A default of type float is a finite number");
        return false;
    }
    return true;
}

/* Two defaults are the same value: numbers by what they are (1 and 1.0;
 * for a float, what binary32 makes of them), anything else as written. */
static bool same_default(const char *type, const nmf_ast_expr_t *a, const nmf_ast_expr_t *b)
{
    double x = 0, y = 0;
    int64_t m = 0, n = 0;
    bool p, q;
    if (!a || !b)
        return a == b;
    if (number_of(a, &x, &m, &p) && number_of(b, &y, &n, &q)) {
        if (type && !strcmp(type, "float"))
            return (float)x == (float)y;
        return p && q ? m == n : x == y;
    }
    const nmf_extern_type_t *named = a->kind == NMF_EXPR_PATH ? a->as.path.names : NULL,
                            *other = b->kind == NMF_EXPR_PATH ? b->as.path.names : NULL;
    if (named || other) /* Parameter types, by their guids. */
        return named && other && nmf_guid_equal(named->guid, other->guid);
    const nmf_extern_type_t *u = a->kind == NMF_EXPR_PATH ? a->as.path.constructs : NULL,
                            *w = b->kind == NMF_EXPR_PATH ? b->as.path.constructs : NULL;
    if (u && w) {
        /* Values of one type, number by number as binary32 keeps them. */
        nmf_ast_arguments_t s = a->as.path.postfix[a->as.path.count - 1].as.call,
                            t = b->as.path.postfix[b->as.path.count - 1].as.call;
        bool same = nmf_guid_equal(u->guid, w->guid) && s.count == t.count;
        for (size_t i = 0; same && i < s.count; i++)
            same = nmf_static_number(s.items[i].value, &x) &&
                   nmf_static_number(t.items[i].value, &y) && (float)x == (float)y;
        return same;
    }
    return nmf_ast_expr_equal(a, b);
}

/* A default as a catalog gives it, a literal that needs no scope to be
 * read: a parameter type as the exact bytes of its guid, which a file
 * saves, also as a member of a structure. */
static void write_literal(nmf_buffer_t *b, const nmf_ast_expr_t *e)
{
    const nmf_extern_type_t *named = e->kind == NMF_EXPR_PATH ? e->as.path.names : NULL;
    if (named) {
        nmf_printf(b, "bytes\"");
        for (unsigned i = 0; i < 8; i++)
            nmf_printf(b, "%02x", (unsigned)((i < 4 ? named->guid.d1 : named->guid.d2) >>
                                             (8 * (i % 4))) &
                                      0xffu);
        nmf_printf(b, "\"");
        return;
    }
    if (e->kind != NMF_EXPR_PATH || !e->as.path.constructs) {
        nmf_ast_write_expr(b, e);
        return;
    }
    nmf_ast_expr_t head = *e;
    head.as.path.count--;
    nmf_ast_write_expr(b, &head);
    nmf_ast_arguments_t args = e->as.path.postfix[e->as.path.count - 1].as.call;
    nmf_printf(b, "(");
    for (size_t i = 0; i < args.count; i++) {
        nmf_printf(b, i ? ", " : "");
        write_literal(b, args.items[i].value);
    }
    nmf_printf(b, ")");
}

static const char *expression_text(declaring_t *d, const nmf_ast_expr_t *e)
{
    nmf_buffer_t b = {0};
    write_literal(&b, e);
    nmf_text_t text = b.failed ? (nmf_text_t){0} : nmf_arena_text(d->st->arena, b.data, b.size);
    free(b.data);
    if (!text.data)
        nmf_static_out_of_memory(d->st);
    return text.data;
}

/* The constants a block with identity sees in its slots' defaults: its own,
 * then those of its file. A name its body declares twice is left to where
 * the body is built. */
static void body_constants(declaring_t *d, const nmf_block_t *block, nmf_static_scope_t *body)
{
    nmf_ast_items_t items = root_of(block)->as.block.items;
    *body = (nmf_static_scope_t){.parent = &d->globals[block->declaration->unit]};
    for (size_t i = 0; i < items.count && !d->st->failed; i++) {
        const nmf_ast_item_t *v = items.data[i];
        bool taken = false;
        for (size_t j = 0; v->kind == NMF_ITEM_CONST && j < body->count; j++)
            taken |= nmf_text_equal(body->bindings[j].name, v->as.variable.name.text);
        if (v->kind == NMF_ITEM_CONST && !taken)
            nmf_static_define(d->st, body, v->as.variable.name, v->as.variable.type,
                              v->as.variable.value);
    }
}

/* The types a default names, from the body of its block. */
typedef struct body_types {
    declaring_t *d;
    size_t scope;
} body_types_t;
static const nmf_extern_type_t *body_type(void *user, nmf_ast_type_ref_t type)
{
    const body_types_t *b = user;
    return nmf_extern_types_constructed(b->d->st, &b->d->blocks->types, &b->d->blocks->scopes,
                                        b->scope, type);
}

static bool default_value(declaring_t *d, const nmf_block_t *block, nmf_static_scope_t *body,
                          const nmf_ast_item_t *v, nmf_block_slot_t *slot,
                          const nmf_ast_expr_t **kept)
{
    body_types_t where = {d, block->declaration->body};
    const nmf_static_types_t types = {body_type, &where}, *outer = d->st->types;
    d->st->types = &types;
    const nmf_ast_expr_t *value = nmf_static_argument(d->st, body, v->as.port.value, 0,
        slot->declared ? nmf_guid_equal(slot->declared->guid, NMF_GUID_FLOAT) :
                         nmf_text_is(v->as.port.type.name.text, "float"));
    d->st->types = outer;
    if (d->st->failed ||
        !nmf_extern_types_hold(d->st, v->as.port.type.name.text.data, slot->declared, value,
                               v->as.port.value->span))
        return false;
    const nmf_ast_search_t saved = {.expression = found_saved};
    if (nmf_ast_search_expr(&saved, value)) {
        fail(d, v->as.port.value->span,
             "A default is a value of its own; it cannot refer to a saved object");
        return false;
    }
    if (!typed_default(d, v->as.port.type.name.text, value, v->as.port.value->span))
        return false;
    slot->value = expression_text(d, value);
    *kept = value;
    return slot->value != NULL;
}

/* The slots' defaults: a prototype's as static values; those of a block
 * without identity, which is no prototype, stay as written, since they are
 * evaluated where an instance is made. */
static bool slot_defaults(declaring_t *d, nmf_block_t *block)
{
    nmf_ast_items_t items = root_of(block)->as.block.items;
    nmf_static_scope_t body = {0};
    bool seen = false;
    size_t filled[NMF_SLOT_KINDS] = {0}, cond = 0;
    for (size_t i = 0; i < items.count; i++) {
        const nmf_ast_item_t *v = items.data[i];
        if (v->kind == NMF_ITEM_PORT && v->as.port.when.text.data) {
            nmf_block_cond_slot_t *cs = &block->conditionals[cond++];
            if (!v->as.port.value)
                continue;
            nmf_block_slot_t tmp = {.name = cs->name, .type = cs->type, .declared = cs->declared};
            if (!seen)
                body_constants(d, block, &body);
            seen = true;
            if (!default_value(d, block, &body, v, &tmp, &cs->default_value))
                return false;
            continue;
        }
        nmf_slot_kind_t kind;
        bool setting;
        if (slot_of(v, &kind, &setting) != A_SLOT)
            continue;
        size_t at = filled[kind]++;
        nmf_block_slot_t *slot = &block->slots[kind][at];
        if (!v->as.port.value)
            continue;
        if (!block->info.identity) {
            if (!(slot->value = expression_text(d, v->as.port.value)))
                return false;
            continue;
        }
        if (!seen)
            body_constants(d, block, &body);
        seen = true;
        if (!default_value(d, block, &body, v, slot, &block->defaults[kind][at]))
            return false;
    }
    return true;
}

/* The slots a setting adds: a pin or output, named for a bool setting or a
 * count of the block, after the slots of its lane the block always has. */
static bool conditional_slots(declaring_t *d, nmf_block_t *block)
{
    nmf_ast_items_t items = root_of(block)->as.block.items;
    bool added[2] = {false, false};
    size_t count = 0;
    for (size_t i = 0; i < items.count; i++)
        count += items.data[i]->kind == NMF_ITEM_PORT && items.data[i]->as.port.when.text.data != NULL;
    if (count) {
        block->conditionals = nmf_static_alloc(d->st, count * sizeof(*block->conditionals));
        if (!block->conditionals)
            return false;
    }
    size_t at = 0;
    for (size_t i = 0; i < items.count; i++) {
        const nmf_ast_item_t *v = items.data[i];
        if (v->kind != NMF_ITEM_PORT)
            continue;
        bool data = !v->as.port.pulse && (v->as.port.lane == NMF_PORT_IN ||
                                          v->as.port.lane == NMF_PORT_OUT);
        bool *lane = &added[v->as.port.lane == NMF_PORT_OUT];
        if (!v->as.port.when.text.data) {
            if (data && *lane) {
                fail(d, v->span, "A slot the block always has comes before those a setting adds");
                return false;
            }
            continue;
        }
        if (!block->info.external || !data) {
            fail(d, v->span, "Only an extern block's pin or output is added by a setting");
            return false;
        }
        *lane = true;
        const nmf_ast_item_t *setting = NULL;
        for (size_t j = 0; j < items.count && !setting; j++) {
            const nmf_ast_item_t *x = items.data[j];
            if (x->kind == NMF_ITEM_PORT && x->as.port.lane == NMF_PORT_SETTING &&
                nmf_text_equal(x->as.port.name.text, v->as.port.when.text))
                setting = x;
        }
        const char *want = v->as.port.when_at_least ? "int" : "bool";
        if (!setting || !nmf_text_is(setting->as.port.type.name.text, want) ||
            setting->as.port.type.qualifier.text.data) {
            fail(d, v->as.port.when.span, "'%s' is not a %s setting of the block",
                 v->as.port.when.text.data, want);
            return false;
        }
        const nmf_extern_type_t *type = NULL;
        if (!declared(d, block->declaration->body, v->as.port.type, &type))
            return false;
        block->conditionals[at++] = (nmf_block_cond_slot_t){
            .lane = v->as.port.lane,
            .name = v->as.port.name.text.data,
            .type = v->as.port.type.name.text.data,
            .declared = type,
            .when = v->as.port.when.text.data,
            .when_at_least = v->as.port.when_at_least,
        };
    }
    block->conditional_count = at;
    return true;
}

static bool has_slot_named(const nmf_block_t *block, nmf_slot_kind_t kind, nmf_text_t name)
{
    for (size_t i = 0; i < block->info.slots[kind]; i++)
        if (nmf_text_is(name, block->slots[kind][i].name))
            return true;
    return false;
}

static bool host_effect_rules(declaring_t *d, nmf_block_t *block)
{
    const nmf_ast_root_t *root = root_of(block);
    const nmf_ast_attribute_t *he = nmf_ast_attribute(root, "host_effects");
    if (he) {
        if (he->value->kind != NMF_VALUE_ARRAY) {
            fail(d, he->value->span, "The attribute 'host_effects' is a list of effect records");
            return false;
        }
        size_t n = he->value->as.array.count;
        block->has_host_effects = true;
        if (n) {
            block->host_effects = nmf_static_alloc(d->st, n * sizeof(*block->host_effects));
            if (!block->host_effects)
                return false;
        }
        for (size_t i = 0; i < n; i++) {
            const nmf_ast_value_t *item = he->value->as.array.items[i];
            if (item->kind != NMF_VALUE_RECORD) {
                fail(d, item->span, "Each entry of 'host_effects' must be an effect record");
                return false;
            }
            nmf_host_effect_t eff = {0};
            bool seen_domain = false, seen_access = false, seen_target = false,
                 seen_pin = false, seen_hierarchy = false;
            for (size_t f = 0; f < item->as.record.count; f++) {
                const nmf_ast_field_t *field = &item->as.record.fields[f];
                const nmf_ast_value_t *v = field->value;
                if (nmf_text_is(field->key, "domain")) {
                    if (seen_domain || v->kind != NMF_VALUE_STRING ||
                        !nmf_effect_domain_parse(v->as.text, &eff.domain)) {
                        fail(d, v->span, seen_domain ? "Duplicate 'domain' in host effect"
                                                     : "Unknown host effect domain");
                        return false;
                    }
                    seen_domain = true;
                } else if (nmf_text_is(field->key, "access")) {
                    if (seen_access || v->kind != NMF_VALUE_STRING ||
                        !nmf_effect_access_parse(v->as.text, &eff.access)) {
                        fail(d, v->span, seen_access ? "Duplicate 'access' in host effect"
                                                     : "Expected 'read', 'write' or 'structure' for host effect access");
                        return false;
                    }
                    seen_access = true;
                } else if (nmf_text_is(field->key, "target")) {
                    if (seen_target || v->kind != NMF_VALUE_BOOL || !v->as.boolean) {
                        fail(d, v->span, seen_target ? "Duplicate 'target' in host effect"
                                                     : "The field 'target' is written 'target: true'; leaving it out is false");
                        return false;
                    }
                    if (!block->info.target) {
                        fail(d, v->span, "Block '%s' has no target slot for 'target: true'",
                             block->info.name);
                        return false;
                    }
                    seen_target = eff.on_target = true;
                } else if (nmf_text_is(field->key, "pin")) {
                    if (seen_pin || v->kind != NMF_VALUE_STRING ||
                        !has_slot_named(block, NMF_SLOT_IN, v->as.text)) {
                        fail(d, v->span, seen_pin ? "Duplicate 'pin' in host effect"
                                                  : "Host effect 'pin' must name a declared pin of the block");
                        return false;
                    }
                    seen_pin = true;
                    eff.pin = v->as.text.data;
                } else if (nmf_text_is(field->key, "hierarchy")) {
                    if (seen_hierarchy || v->kind != NMF_VALUE_STRING ||
                        !has_slot_named(block, NMF_SLOT_IN, v->as.text)) {
                        fail(d, v->span, seen_hierarchy ? "Duplicate 'hierarchy' in host effect"
                                                        : "Host effect 'hierarchy' must name a declared pin of the block");
                        return false;
                    }
                    seen_hierarchy = true;
                    eff.hierarchy = v->as.text.data;
                    for (size_t s = 0; s < root->as.block.items.count; s++) {
                        const nmf_ast_item_t *p = root->as.block.items.data[s];
                        bool hdef = true;
                        if (p->kind == NMF_ITEM_PORT && !p->as.port.pulse &&
                            p->as.port.lane == NMF_PORT_IN &&
                            nmf_text_equal(p->as.port.name.text, v->as.text) &&
                            p->as.port.value && nmf_static_bool(p->as.port.value, &hdef) && !hdef) {
                            eff.hierarchy_false_default = true;
                            break;
                        }
                    }
                } else {
                    fail(d, v->span, "Unknown field '%.*s' in host effect",
                         (int)field->key.size, field->key.data);
                    return false;
                }
            }
            if (!seen_domain || !seen_access) {
                fail(d, item->span, "A host effect requires both 'domain' and 'access'");
                return false;
            }
            if (eff.access == NMF_EFFECT_STRUCTURE && eff.domain != NMF_DOMAIN_ARRAY &&
                eff.domain != NMF_DOMAIN_GROUP && eff.domain != NMF_DOMAIN_SCENE) {
                fail(d, item->span, "'structure' access applies only to 'array', 'group' or 'scene'");
                return false;
            }
            if (eff.on_target && eff.pin) {
                fail(d, item->span, "A host effect scopes to either 'target' or 'pin', not both");
                return false;
            }
            if (eff.hierarchy && !eff.on_target && !eff.pin) {
                fail(d, item->span, "Host effect 'hierarchy' requires 'target: true' or 'pin'");
                return false;
            }
            for (size_t j = 0; j < i; j++)
                if (nmf_host_effect_equal(&block->host_effects[j], &eff)) {
                    fail(d, item->span, "Duplicate host effect entry");
                    return false;
                }
            block->host_effects[i] = eff;
        }
        block->host_effect_count = n;
    }
    const nmf_ast_attribute_t *ci = nmf_ast_attribute(root, "cancel_inputs");
    if (ci) {
        if (ci->value->kind != NMF_VALUE_ARRAY || !ci->value->as.array.count) {
            fail(d, ci->value->span,
                 "The attribute 'cancel_inputs' is a nonempty list of input names; leaving it out is none");
            return false;
        }
        size_t n = ci->value->as.array.count;
        block->cancel_inputs = nmf_static_alloc(d->st, n * sizeof(*block->cancel_inputs));
        if (!block->cancel_inputs)
            return false;
        for (size_t i = 0; i < n; i++) {
            const nmf_ast_value_t *v = ci->value->as.array.items[i];
            if (v->kind != NMF_VALUE_STRING || !has_slot_named(block, NMF_SLOT_PULSE_IN, v->as.text)) {
                fail(d, v->span, "Each entry of 'cancel_inputs' must name a declared input pulse of the block");
                return false;
            }
            for (size_t j = 0; j < i; j++)
                if (nmf_text_is(v->as.text, block->cancel_inputs[j])) {
                    fail(d, v->span, "Duplicate input '%s' in 'cancel_inputs'", v->as.text.data);
                    return false;
                }
            block->cancel_inputs[i] = v->as.text.data;
        }
        block->cancel_input_count = n;
    }
    return true;
}

static bool message_handler(const nmf_ast_item_t *v, void *user)
{
    (void)user;
    return v->kind == NMF_ITEM_HANDLER && nmf_text_is(nmf_ast_callee(v->as.handler.event), "message");
}

/* What a declaration says, and the rules it follows by itself. */
static bool describe(declaring_t *d, nmf_block_t *block)
{
    const nmf_ast_root_t *root = root_of(block);
    const nmf_scope_block_t *where = block->declaration;
    block->info.name = root->name.text.data;
    /* As the caller named it, without the virtual root of sources in memory. */
    const char *path = d->sources->units[where->unit].path;
    block->info.path = path && path[0] == '/' ? path + 1 : path;
    block->info.place = d->blocks->scopes.items[where->scope].path;
    block->info.external = root->as.block.external;
    block->info.parameters = root->as.block.parameter_count;
    block->behavior = !block->info.external && nmf_ast_behavior_items(root->as.block.items);
    if (!slot_shape(d, block) || !identity(d, block) || !parameters(d, block) ||
        !slot_rules(d, block) || !conditional_slots(d, block) || !host_effect_rules(d, block))
        return false;
    const nmf_ast_search_t receives = {.item = message_handler};
    if (!block->info.external && nmf_ast_search_items(&receives, root->as.block.items))
        block->info.flags |= NMF_BEHAVIOR_MESSAGE_RECEIVER;
    return true;
}

/* ---- One prototype per guid -------------------------------------------- */

static bool same_guid(const void *a, const void *b)
{
    return nmf_guid_equal(((const nmf_block_t *)a)->info.guid, ((const nmf_block_t *)b)->info.guid);
}
static bool same_words(const char *a, const char *b)
{
    return a == b || (a && b && !strcmp(a, b));
}

static const char *const kind_words[NMF_SLOT_KINDS] = {"in", "out", "pin", "pout",
                                                       "local and setting"};

/* What two extern blocks of one guid first differ in; NULL for nothing. */
static const char *difference(const nmf_block_t *a, const nmf_block_t *b, nmf_buffer_t *text)
{
    if (strcmp(a->info.name, b->info.name))
        return "their names";
    if (a->info.version != b->info.version)
        return "their versions";
    if (a->info.compatible_class_id != b->info.compatible_class_id ||
        !nmf_extern_types_same(a->info.compatible_class, a->info.compatible_declared,
                   b->info.compatible_class, b->info.compatible_declared))
        return "their compatible classes";
    if (!same_words(a->info.target, b->info.target))
        return "their targets";
    if (a->info.flags != b->info.flags)
        return "their behavior flags";
    for (size_t kind = 0; kind < NMF_SLOT_KINDS; kind++) {
        bool differs = a->info.slots[kind] != b->info.slots[kind];
        for (size_t i = 0; !differs && i < a->info.slots[kind]; i++) {
            const nmf_block_slot_t *s = &a->slots[kind][i], *t = &b->slots[kind][i];
            differs = strcmp(s->name, t->name) ||
                      !nmf_extern_types_same(s->type, s->declared, t->type, t->declared) ||
                      s->setting != t->setting ||
                      !same_default(s->type, a->defaults[kind][i], b->defaults[kind][i]);
        }
        if (differs) {
            nmf_printf(text, "their %s slots", kind_words[kind]);
            return text->data ? text->data : "their slots";
        }
    }
    if (a->conditional_count != b->conditional_count)
        return "their conditional slots";
    for (size_t i = 0; i < a->conditional_count; i++) {
        const nmf_block_cond_slot_t *s = &a->conditionals[i], *t = &b->conditionals[i];
        if (s->lane != t->lane || strcmp(s->name, t->name) ||
            !nmf_extern_types_same(s->type, s->declared, t->type, t->declared) ||
            strcmp(s->when, t->when) || s->when_at_least != t->when_at_least ||
            !same_default(s->type, s->default_value, t->default_value))
            return "their conditional slots";
    }
    if (a->has_host_effects != b->has_host_effects || a->host_effect_count != b->host_effect_count)
        return "their host effects";
    for (size_t i = 0; i < a->host_effect_count; i++)
        if (!nmf_host_effect_equal(&a->host_effects[i], &b->host_effects[i]))
            return "their host effects";
    if (a->cancel_input_count != b->cancel_input_count)
        return "their cancel inputs";
    for (size_t i = 0; i < a->cancel_input_count; i++)
        if (strcmp(a->cancel_inputs[i], b->cancel_inputs[i]))
            return "their cancel inputs";
    return NULL;
}

/* Declarations of one guid are one prototype: extern blocks that say the
 * same. Each is compared with the first of its guid. A clash is reported at
 * the later one, or at a source's when the other is a library's. */
static bool one_prototype_per_guid(declaring_t *d)
{
    nmf_set_t guids = {.same = same_guid};
    bool ok = true;
    for (size_t j = 0; ok && j < d->blocks->count; j++) {
        const nmf_block_t *b = &d->blocks->items[j];
        if (!b->info.identity)
            continue;
        const nmf_block_t *a = nmf_set_add(&guids, nmf_hash_guid(b->info.guid), b);
        if (!a) {
            nmf_static_out_of_memory(d->st);
            ok = false;
            break;
        }
        if (a == b)
            continue;
        const nmf_block_t *at =
            nmf_sources_blame_first(d->sources, a->declaration->unit, b->declaration->unit) ? a
                                                                                            : b;
        const nmf_ast_attribute_t *guid = nmf_ast_attribute(root_of(at), "guid");
        d->st->source = nmf_sources_text(d->sources, at->declaration->unit);
        if (!a->info.external || !b->info.external) {
            fail(d, guid->value->span,
                 "Blocks '%s' and '%s' have the same guid; a block definition is a prototype of "
                 "its own",
                 a->info.name, b->info.name);
            ok = false;
            break;
        }
        nmf_buffer_t text = {0};
        const char *differs = difference(a, b, &text);
        if (differs)
            fail(d, guid->value->span, "Blocks '%s' and '%s' have the same guid but differ in %s",
                 a->info.name, b->info.name, differs);
        free(text.data);
        ok = !differs;
    }
    nmf_set_release(&guids);
    return ok;
}

/* ---- Declaring all ----------------------------------------------------- */

bool nmf_blocks_declare(nmf_static_t *st, nmf_static_scope_t *globals,
                        const nmf_sources_t *sources, nmf_blocks_t *out)
{
    declaring_t d = {.st = st, .globals = globals, .sources = sources, .blocks = out};
    *out = (nmf_blocks_t){0};
    if (!nmf_scopes_build(&out->scopes, st, sources) ||
        !nmf_extern_types_declare(st, sources, &out->scopes, &out->types) ||
        !nmf_operations_declare(st, sources, &out->scopes, &out->types, &out->operations,
                                &out->source_operations))
        return false;
    out->count = out->scopes.block_count;
    out->items = out->count ? nmf_static_alloc(st, out->count * sizeof(*out->items)) : NULL;
    if (out->count && !out->items)
        return false;
    for (size_t i = 0; i < out->count && !st->failed; i++) {
        out->items[i] = (nmf_block_t){.declaration = &out->scopes.blocks[i]};
        st->source = nmf_sources_text(sources, out->scopes.blocks[i].unit);
        describe(&d, &out->items[i]);
    }
    if (st->failed || !nmf_block_graph_check(st, sources, out))
        return false;
    for (size_t i = 0; i < out->count && !st->failed; i++) {
        st->source = nmf_sources_text(sources, out->scopes.blocks[i].unit);
        slot_defaults(&d, &out->items[i]);
    }
    return !st->failed && one_prototype_per_guid(&d);
}

const nmf_block_t *nmf_blocks_resolve(const nmf_blocks_t *b, size_t scope, nmf_ast_type_name_t type)
{
    size_t number = nmf_scopes_resolve(&b->scopes, scope, type);
    return number == NMF_NO_BLOCK ? NULL : &b->items[number];
}

bool nmf_block_is_pure_behavior(const nmf_block_t *block)
{
    if (!block || !block->info.identity || block->info.external || !block->behavior)
        return false;
    nmf_ast_items_t items = root_of(block)->as.block.items;
    for (size_t i = 0; i < items.count; i++) {
        const nmf_ast_item_t *v = items.data[i];
        switch (v->kind) {
        case NMF_ITEM_PORT:
            if (!v->as.port.pulse && v->as.port.lane == NMF_PORT_TARGET)
                return false;
            break;
        case NMF_ITEM_HANDLER:
        case NMF_ITEM_REG:
        case NMF_ITEM_CONST:
        case NMF_ITEM_LIFECYCLE:
        case NMF_ITEM_FSM:
        case NMF_ITEM_DECLARATION:
        case NMF_ITEM_ORDER:
        case NMF_ITEM_TIMER:
            break;
        default:
            return false;
        }
    }
    return true;
}

/* ---- What the public interface gives ----------------------------------- */

void nmf_block_describe(const nmf_block_t *block, nmf_block_info_t *out)
{
    if (!out)
        return;
    *out = block ? block->info : (nmf_block_info_t){0};
}

bool nmf_block_slot(const nmf_block_t *block, nmf_slot_kind_t kind, size_t index,
                    nmf_block_slot_t *out)
{
    if (!block || !out || (unsigned)kind >= NMF_SLOT_KINDS || index >= block->info.slots[kind])
        return false;
    *out = block->slots[kind][index];
    return true;
}

/* ---- The identity of an inline instance --------------------------------- */

void nmf_block_identity_write(nmf_buffer_t *b, nmf_guid_t guid, uint32_t version)
{
    nmf_printf(b, "%08X-%08X %u", guid.d1, guid.d2, version);
}

bool nmf_block_identity_read(const char *text, nmf_guid_t *guid, uint32_t *version)
{
    unsigned d1, d2, v;
    int end = -1;
    if (!text || strlen(text) < 19 || text[8] != '-' || text[17] != ' ' ||
        sscanf(text, "%8X-%8X %u%n", &d1, &d2, &v, &end) != 3 || end < 0 || text[end])
        return false;
    *guid = (nmf_guid_t){d1, d2};
    *version = v;
    return true;
}
