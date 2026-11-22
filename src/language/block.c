/* The building blocks sources declare: what each declaration says, and the
 * checks it passes without a host (§3.10.5). Names, guids and slot names are
 * found through hash tables, and recursion and closedness are decided on the
 * graph of definitions and the modules they instantiate, each scanned once. */
#include "block.h"

#include "../model/behavior_flags.h"
#include "../model/set.h"

#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define fail(d, span, ...) nmf_static_fail((d)->st, (span), __VA_ARGS__)

/* ---- Keys of hash sets ---------------------------------------------- */

static bool same_text(const void *a, const void *b)
{
    return nmf_text_equal(*(const nmf_text_t *)a, *(const nmf_text_t *)b);
}
static bool same_pointer(const void *a, const void *b)
{
    return a == b;
}
static uint64_t hash_pointer(const void *p)
{
    uintptr_t value = (uintptr_t)p;
    return nmf_hash_done(nmf_hash_bytes(NMF_HASH_SEED, &value, sizeof(value)));
}

/* ---- What each source declares, by name --------------------------------- */

typedef enum name_kind {
    NAME_DECLARATION, /* a module or a block: one namespace */
    NAME_EXTERN,      /* an extern object or array of the file */
    NAME_ALIAS        /* the alias of an imported source */
} name_kind_t;

typedef struct name {
    size_t unit;
    name_kind_t kind;
    nmf_text_t text;
    const nmf_ast_root_t *module; /* NAME_DECLARATION: a module, */
    nmf_block_t *block;           /* or a block. */
    const char *what;             /* NAME_EXTERN: "an extern object" or "an extern array". */
    size_t to;                    /* NAME_ALIAS: the source it imports. */
    size_t node;                  /* A module's node in the graph; SIZE_MAX for none yet. */
} name_t;

struct nmf_block_names {
    nmf_set_t set;
};

static bool same_name(const void *a, const void *b)
{
    const name_t *x = a, *y = b;
    return x->unit == y->unit && x->kind == y->kind && nmf_text_equal(x->text, y->text);
}
static uint64_t hash_name(const name_t *n)
{
    uint64_t h = nmf_hash_bytes(NMF_HASH_SEED, &n->unit, sizeof(n->unit));
    h = nmf_hash_bytes(h, &n->kind, sizeof(n->kind));
    return nmf_hash_done(nmf_hash_bytes(h, n->text.data, n->text.size));
}
static name_t *name_find(const nmf_blocks_t *b, size_t unit, name_kind_t kind, nmf_text_t text)
{
    if (!b->names)
        return NULL;
    const name_t key = {.unit = unit, .kind = kind, .text = text};
    return (name_t *)nmf_set_find(&b->names->set, hash_name(&key), &key);
}
/* What a node's type names from `unit`: a module or a block, or NULL. */
static name_t *declaration(const nmf_blocks_t *b, size_t unit, nmf_text_t scope, nmf_text_t text)
{
    if (scope.size && !nmf_text_is(scope, "file")) {
        const name_t *alias = name_find(b, unit, NAME_ALIAS, scope);
        if (!alias)
            return NULL;
        unit = alias->to;
    }
    return name_find(b, unit, NAME_DECLARATION, text);
}

const nmf_block_t *nmf_blocks_find(const nmf_blocks_t *blocks, const nmf_sources_t *sources,
                                   size_t unit, nmf_text_t scope, nmf_text_t name)
{
    (void)sources;
    const name_t *n = blocks->count ? declaration(blocks, unit, scope, name) : NULL;
    return n ? n->block : NULL;
}

/* ---- Declaring --------------------------------------------------------- */

typedef struct declaring {
    nmf_static_t *st;
    nmf_static_scope_t *globals;
    const nmf_sources_t *sources;
    nmf_blocks_t *blocks;
} declaring_t;

static void out_of_memory(declaring_t *d)
{
    if (!d->st->failed)
        nmf_diagnostics_add(d->st->diagnostics, NMF_DIAGNOSTIC_MEMORY, d->st->source,
                            (nmf_span_t){0}, "Out of memory");
    d->st->failed = true;
}
static void *allocate(declaring_t *d, size_t size)
{
    void *memory = nmf_arena_alloc(d->st->arena, size ? size : 1);
    if (!memory)
        out_of_memory(d);
    return memory;
}
static void enter(declaring_t *d, size_t unit)
{
    d->st->source = &d->sources->units[unit].tree->source;
}

/* Add a name to the index; the entry already there when it is taken. */
static name_t *name_add(declaring_t *d, size_t unit, name_kind_t kind, nmf_text_t text)
{
    name_t *n = allocate(d, sizeof(*n));
    if (!n)
        return NULL;
    *n = (name_t){.unit = unit, .kind = kind, .text = text, .node = SIZE_MAX};
    name_t *there = (name_t *)nmf_set_add(&d->blocks->names->set, hash_name(n), n);
    if (!there)
        out_of_memory(d);
    return there;
}

/* Every source's aliases, file-level externs and modules. A module declared
 * twice was reported when it was declared; the first one stays. */
static bool index_names(declaring_t *d)
{
    d->blocks->names = allocate(d, sizeof(*d->blocks->names));
    if (!d->blocks->names)
        return false;
    d->blocks->names->set = (nmf_set_t){.arena = d->st->arena, .same = same_name};
    for (size_t i = 0; i < d->sources->import_count; i++) {
        const nmf_import_t *import = &d->sources->imports[i];
        nmf_text_t alias = {import->alias, strlen(import->alias)};
        name_t *n = name_add(d, import->from, NAME_ALIAS, alias);
        if (!n)
            return false;
        n->to = import->to;
    }
    for (size_t unit = 0; unit < d->sources->count; unit++) {
        const nmf_ast_t *tree = d->sources->units[unit].tree;
        for (size_t i = 0; i < tree->root_count; i++) {
            const nmf_ast_root_t *root = tree->roots[i];
            name_t *n = NULL;
            if (root->kind == NMF_ROOT_MODULE) {
                if ((n = name_add(d, unit, NAME_DECLARATION, root->name.text)) && !n->module)
                    n->module = root;
            } else if (root->kind == NMF_ROOT_EXTERN) {
                const nmf_ast_item_t *item = root->as.item;
                const nmf_ast_name_t *name = nmf_ast_item_name(item);
                if (!name)
                    continue;
                if ((n = name_add(d, unit, NAME_EXTERN, name->text)))
                    n->what = item->kind == NMF_ITEM_EXTERN_OBJECT ? "an extern object"
                                                                   : "an extern array";
            } else
                continue;
            if (!n)
                return false;
        }
    }
    return true;
}

static const nmf_ast_attribute_t *attribute(const nmf_ast_root_t *root, const char *name)
{
    for (size_t i = 0; i < root->attribute_count; i++)
        if (!strcmp(root->attributes[i].name.text.data, name))
            return &root->attributes[i];
    return NULL;
}

/* The name a call expression calls, such as "object" in object(3); empty
 * text for anything else. */
static nmf_text_t callee(const nmf_ast_expr_t *e)
{
    return e && e->kind == NMF_EXPR_PATH && e->as.path.count &&
                   e->as.path.postfix[0].kind == NMF_POSTFIX_CALL
               ? e->as.path.name.text
               : (nmf_text_t){0};
}
/* A call that names saved data: object(...) or saved_value(...). */
static bool saved_reference(const nmf_ast_expr_t *e)
{
    nmf_text_t name = callee(e);
    return nmf_text_is(name, "object") || nmf_text_is(name, "saved_value");
}
/* The words the language has for value types that slots may use. */
static bool value_word(nmf_text_t type)
{
    return nmf_text_is(type, "int") || nmf_text_is(type, "bool") || nmf_text_is(type, "float") ||
           nmf_text_is(type, "str");
}

/* ---- Identity and flags ------------------------------------------------ */

typedef struct word {
    const char *text;
    uint32_t flag;
} word_t;

static const word_t variable_words[] = {{"in", NMF_BEHAVIOR_VARIABLE_INPUTS},
                                        {"out", NMF_BEHAVIOR_VARIABLE_OUTPUTS},
                                        {"pin", NMF_BEHAVIOR_VARIABLE_PARAMETER_INPUTS},
                                        {"pout", NMF_BEHAVIOR_VARIABLE_PARAMETER_OUTPUTS},
                                        {NULL, 0}};
static const word_t creates_words[] = {{"in", NMF_BEHAVIOR_CREATES_INPUTS},
                                       {"out", NMF_BEHAVIOR_CREATES_OUTPUTS},
                                       {"pin", NMF_BEHAVIOR_CREATES_PARAMETER_INPUTS},
                                       {"pout", NMF_BEHAVIOR_CREATES_PARAMETER_OUTPUTS},
                                       {"local", NMF_BEHAVIOR_CREATES_LOCALS},
                                       {NULL, 0}};
static const word_t messages_words[] = {{"send", NMF_BEHAVIOR_MESSAGE_SENDER},
                                        {"receive", NMF_BEHAVIOR_MESSAGE_RECEIVER},
                                        {NULL, 0}};
static const word_t editor_words[] = {{"settings", NMF_BEHAVIOR_CUSTOM_SETTINGS_DIALOG},
                                      {"parameters", NMF_BEHAVIOR_CUSTOM_EDIT_DIALOG},
                                      {NULL, 0}};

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

static bool hex_word(const char *text, uint32_t *out)
{
    uint32_t value = 0;
    for (size_t i = 0; i < 8; i++) {
        char c = text[i];
        int digit = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
        if (digit < 0)
            return false;
        value = value << 4 | (uint32_t)digit;
    }
    *out = value;
    return true;
}

/* What only an extern block may write, and why a definition does not. */
static const struct {
    const char *key;
    const char *reason;
} external_only[] = {
    {"variable", "has the slots its body is written with"},
    {"creates", "does not change its slots while it runs"},
    {"messages", "sends and receives what its body says"},
    {"editor", "has no dialog of native code"},
};

static bool identity(declaring_t *d, nmf_block_t *block)
{
    const nmf_ast_root_t *root = block->root;
    const char *name = root->name.text.data;
    for (size_t i = 0; !block->info.external && i < sizeof(external_only) / sizeof(*external_only);
         i++) {
        const nmf_ast_attribute_t *a = attribute(root, external_only[i].key);
        if (a) {
            fail(d, a->name.span, "A block definition %s; '%s' is written only on an extern block",
                 external_only[i].reason, external_only[i].key);
            return false;
        }
    }
    const nmf_ast_attribute_t *guid = attribute(root, "guid"), *version = attribute(root, "version");
    if (!guid || !version) {
        fail(d, root->name.span,
             "Block '%s' has no '%s'; a block's identity is written "
             "'@[guid: guid\"XXXXXXXX-XXXXXXXX\", version: N]'",
             name, guid ? "version" : "guid");
        return false;
    }
    if (guid->value->kind != NMF_VALUE_GUID || guid->value->as.text.size != 17 ||
        !hex_word(guid->value->as.text.data, &block->info.guid.d1) ||
        !hex_word(guid->value->as.text.data + 9, &block->info.guid.d2)) {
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

    const nmf_ast_attribute_t *cls = attribute(root, "compatible_class");
    if (cls) {
        if (block->info.target) {
            fail(d, cls->name.span,
                 "Block '%s' has a target, whose type is its compatible class; "
                 "'compatible_class' is not written",
                 name);
            return false;
        }
        if (cls->value->kind != NMF_VALUE_STRING || !cls->value->as.text.size) {
            fail(d, cls->value->span,
                 "The attribute 'compatible_class' names a class by the parameter type that "
                 "refers to its objects, as a string");
            return false;
        }
        if (value_word(cls->value->as.text)) {
            fail(d, cls->value->span,
                 "The attribute 'compatible_class' names a type that refers to objects; '%s' is "
                 "a value type",
                 cls->value->as.text.data);
            return false;
        }
        block->info.compatible_class = cls->value->as.text.data;
    }
    static const struct {
        const char *key;
        const word_t *words;
    } sets[] = {{"variable", variable_words},
                {"creates", creates_words},
                {"messages", messages_words},
                {"editor", editor_words}};
    for (size_t i = 0; i < sizeof(sets) / sizeof(*sets); i++) {
        const nmf_ast_attribute_t *a = attribute(root, sets[i].key);
        if (a && !flag_set(d, a, sets[i].words, &block->info.flags))
            return false;
    }
    return true;
}

/* ---- Slots ------------------------------------------------------------- */

typedef enum slot_role { NOT_A_SLOT, A_SLOT, THE_TARGET } slot_role_t;

static slot_role_t slot_of(const nmf_ast_item_t *v, nmf_slot_kind_t *kind, bool *setting)
{
    if (v->kind != NMF_ITEM_PORT)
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
        *real = v->as.real;
    else
        return false;
    if (*exact)
        *real = (double)*integer;
    return true;
}

static bool found_saved(const nmf_ast_expr_t *e, void *user)
{
    (void)user;
    return saved_reference(e);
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
    if (nmf_text_is(type, "str") && !nmf_static_string(value, &s)) {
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
    return nmf_ast_expr_equal(a, b);
}

static bool default_value(declaring_t *d, nmf_block_t *block, const nmf_ast_item_t *v,
                          nmf_block_slot_t *slot, const nmf_ast_expr_t **kept)
{
    const nmf_ast_expr_t *value =
        nmf_static_eval(d->st, &d->globals[block->unit], v->as.port.value, 0);
    if (d->st->failed)
        return false;
    const nmf_ast_search_t saved = {.expression = found_saved};
    if (nmf_ast_search_expr(&saved, value)) {
        fail(d, v->as.port.value->span,
             "A default is a value of its own; it cannot refer to a saved object");
        return false;
    }
    if (!typed_default(d, v->as.port.type.text, value, v->as.port.value->span))
        return false;
    nmf_buffer_t b = {0};
    nmf_ast_write_expr(&b, value);
    nmf_text_t text = b.failed ? (nmf_text_t){0} : nmf_arena_text(d->st->arena, b.data, b.size);
    free(b.data);
    if (!text.data) {
        out_of_memory(d);
        return false;
    }
    slot->value = text.data;
    *kept = value;
    return true;
}

static bool slots(declaring_t *d, nmf_block_t *block)
{
    nmf_ast_items_t items = block->root->as.block.items;
    const nmf_ast_item_t *target = NULL;
    for (size_t i = 0; i < items.count; i++) {
        nmf_slot_kind_t kind;
        bool setting;
        slot_role_t role = slot_of(items.data[i], &kind, &setting);
        if (role == A_SLOT)
            block->info.slots[kind]++;
        else if (role == THE_TARGET && target) {
            fail(d, items.data[i]->span, "Block '%s' has more than one target",
                 block->root->name.text.data);
            return false;
        } else if (role == THE_TARGET)
            target = items.data[i];
    }
    for (size_t kind = 0; kind < NMF_SLOT_KINDS; kind++) {
        block->slots[kind] = allocate(d, block->info.slots[kind] * sizeof(nmf_block_slot_t));
        block->defaults[kind] = allocate(d, block->info.slots[kind] * sizeof(nmf_ast_expr_t *));
        if (!block->slots[kind] || !block->defaults[kind])
            return false;
    }
    /* A definition's slots are the ports of its graph: one name each. */
    nmf_set_t names = {.same = same_text};
    size_t filled[NMF_SLOT_KINDS] = {0};
    bool ok = true;
    for (size_t i = 0; ok && i < items.count; i++) {
        const nmf_ast_item_t *v = items.data[i];
        nmf_slot_kind_t kind;
        bool setting;
        slot_role_t role = slot_of(v, &kind, &setting);
        if (role == NOT_A_SLOT)
            continue;
        if (!block->info.external) {
            const void *there =
                nmf_set_add(&names, nmf_hash_text(v->as.port.name.text), &v->as.port.name.text);
            if (!there)
                out_of_memory(d);
            else if (there != &v->as.port.name.text)
                fail(d, v->as.port.name.span, "'%s' is declared twice in this block",
                     v->as.port.name.text.data);
            if (!there || there != &v->as.port.name.text) {
                ok = false;
                break;
            }
        }
        if (role == THE_TARGET) {
            if (value_word(v->as.port.type.text)) {
                fail(d, v->as.port.type.span, "A target refers to an object; '%s' is a value type",
                     v->as.port.type.text.data);
                ok = false;
            } else if (v->as.port.value) {
                fail(d, v->as.port.value->span,
                     "A block's target has no default; what it targets is set where a node is "
                     "made");
                ok = false;
            }
            continue;
        }
        size_t at = filled[kind]++;
        nmf_block_slot_t *slot = &block->slots[kind][at];
        *slot = (nmf_block_slot_t){.name = v->as.port.name.text.data, .setting = setting};
        if (!v->as.port.pulse)
            slot->type = v->as.port.type.text.data;
        if (v->as.port.value)
            ok = default_value(d, block, v, slot, &block->defaults[kind][at]);
    }
    nmf_set_release(&names);
    /* A target makes a block targetable, and its type names the class. */
    if (ok && target) {
        block->info.flags |= NMF_BEHAVIOR_TARGETABLE;
        block->info.target = target->as.port.name.text.data;
        block->info.compatible_class = target->as.port.type.text.data;
    }
    return ok;
}

static bool message_handler(const nmf_ast_item_t *v, void *user)
{
    (void)user;
    return v->kind == NMF_ITEM_HANDLER && nmf_text_is(callee(v->as.handler.event), "message");
}

static bool declare(declaring_t *d, nmf_block_t *block)
{
    const nmf_ast_root_t *root = block->root;
    block->info.name = root->name.text.data;
    /* As the caller named it, without the virtual root of sources in memory. */
    const char *path = d->sources->units[block->unit].path;
    block->info.path = path && path[0] == '/' ? path + 1 : path;
    block->info.external = root->as.block.external;
    name_t *n = name_add(d, block->unit, NAME_DECLARATION, root->name.text);
    if (!n)
        return false;
    if (n->module || n->block) {
        fail(d, root->name.span, "'%s' is declared twice in this file", root->name.text.data);
        return false;
    }
    n->block = block;
    if (!slots(d, block) || !identity(d, block))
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
static uint64_t hash_guid(nmf_guid_t guid)
{
    return nmf_hash_done(nmf_hash_bytes(nmf_hash_bytes(NMF_HASH_SEED, &guid.d1, 4), &guid.d2, 4));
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
    if (!same_words(a->info.compatible_class, b->info.compatible_class))
        return "their compatible classes";
    if (!same_words(a->info.target, b->info.target))
        return "their targets";
    if (a->info.flags != b->info.flags)
        return "their behavior flags";
    for (size_t kind = 0; kind < NMF_SLOT_KINDS; kind++) {
        bool differs = a->info.slots[kind] != b->info.slots[kind];
        for (size_t i = 0; !differs && i < a->info.slots[kind]; i++) {
            const nmf_block_slot_t *s = &a->slots[kind][i], *t = &b->slots[kind][i];
            differs = strcmp(s->name, t->name) || !same_words(s->type, t->type) ||
                      s->setting != t->setting ||
                      !same_default(s->type, a->defaults[kind][i], b->defaults[kind][i]);
        }
        if (differs) {
            nmf_printf(text, "their %s slots", kind_words[kind]);
            return text->data ? text->data : "their slots";
        }
    }
    return NULL;
}

/* Declarations of one guid are one prototype: extern blocks that say the
 * same. Each is compared with the first of its guid. */
static bool one_prototype_per_guid(declaring_t *d)
{
    nmf_set_t guids = {.same = same_guid};
    bool ok = true;
    for (size_t j = 0; ok && j < d->blocks->count; j++) {
        const nmf_block_t *b = &d->blocks->items[j];
        const nmf_block_t *a = nmf_set_add(&guids, hash_guid(b->info.guid), b);
        if (!a) {
            out_of_memory(d);
            ok = false;
            break;
        }
        if (a == b)
            continue;
        const nmf_ast_attribute_t *guid = attribute(b->root, "guid");
        enter(d, b->unit);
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

/* ---- Closedness and recursion ------------------------------------------ */

/* What would let a body see a document: a declaration, a call that names
 * saved data, or one of its file's externs. */
typedef struct offence {
    enum { CLEAN, DECLARES, CALLS, USES } what;
    const char *word; /* DECLARES: the declaration; USES: the extern's kind. */
    nmf_text_t name;  /* CALLS: the call; USES: the extern. */
    nmf_span_t span;
} offence_t;

static const struct {
    nmf_item_kind_t kind;
    const char *word;
} foreign_items[] = {
    {NMF_ITEM_REF, "a ref"},
    {NMF_ITEM_EXTERN_OBJECT, "an extern object"},
    {NMF_ITEM_EXTERN_ARRAY, "an extern array"},
    {NMF_ITEM_DELETE, "a delete"},
    {NMF_ITEM_DELETE_REGION, "a delete"},
    {NMF_ITEM_REPLACE, "a replace"},
    {NMF_ITEM_GENERATED, "a generated region"},
    {NMF_ITEM_CLOCK_WAVE, "a clock wave"},
};

static void offence_text(nmf_buffer_t *b, const offence_t *o)
{
    if (o->what == DECLARES)
        nmf_printf(b, "declare %s", o->word);
    else if (o->what == CALLS)
        nmf_printf(b, "name a saved object with %s(...)", o->name.data);
    else
        nmf_printf(b, "use '%s', %s of its file", o->name.data, o->word);
}

/* A definition, or a module one instantiates directly or through others. */
typedef struct node {
    const nmf_ast_root_t *root;
    nmf_block_t *block; /* NULL for a module. */
    size_t unit;
    size_t *edges;
    size_t edge_count, edge_capacity;
    offence_t offence;          /* In its own body. */
    const struct node *culprit; /* The module whose offence it would bring in; modules only. */
    size_t index, low;          /* Tarjan's numbers; index zero is not yet visited. */
    bool on_stack;
} node_t;

typedef struct graph {
    declaring_t *d;
    node_t *nodes;
    size_t count, capacity;
    size_t *stack;
    size_t depth, counter;
    bool failed;
} graph_t;

static size_t add_node(graph_t *g, const nmf_ast_root_t *root, nmf_block_t *block, size_t unit)
{
    if (g->count == g->capacity) {
        size_t capacity = g->capacity ? g->capacity * 2 : 16;
        node_t *grown = realloc(g->nodes, capacity * sizeof(*grown));
        if (!grown) {
            g->failed = true;
            return SIZE_MAX;
        }
        g->nodes = grown;
        g->capacity = capacity;
    }
    g->nodes[g->count] = (node_t){.root = root, .block = block, .unit = unit};
    return g->count++;
}
static void add_edge(graph_t *g, size_t from, size_t to)
{
    node_t *n = &g->nodes[from];
    if (n->edge_count == n->edge_capacity) {
        size_t capacity = n->edge_capacity ? n->edge_capacity * 2 : 4;
        size_t *grown = realloc(n->edges, capacity * sizeof(*grown));
        if (!grown) {
            g->failed = true;
            return;
        }
        n->edges = grown;
        n->edge_capacity = capacity;
    }
    n->edges[n->edge_count++] = to;
}

typedef struct scan {
    graph_t *g;
    size_t node, unit;
    nmf_set_t locals; /* Names the body declares, which hide its file's. */
    nmf_set_t keys;   /* Argument keys, which are not references. */
    offence_t first;
} scan_t;

static void note(scan_t *s, offence_t o)
{
    if (s->first.what == CLEAN)
        s->first = o;
}
static void add_local(scan_t *s, const nmf_text_t *name)
{
    if (name->size && !nmf_set_add(&s->locals, nmf_hash_text(*name), name))
        s->g->failed = true;
}

static bool local_item(const nmf_ast_item_t *v, void *user)
{
    scan_t *s = user;
    const nmf_ast_name_t *name = nmf_ast_item_name(v);
    if (name)
        add_local(s, &name->text);
    if (v->kind == NMF_ITEM_GENERATE)
        add_local(s, &v->as.generate.variable.text);
    return false;
}
static bool local_statement(const nmf_ast_stmt_t *v, void *user)
{
    scan_t *s = user;
    if (v->kind == NMF_STMT_LET)
        add_local(s, &v->as.let.name.text);
    else if (v->kind == NMF_STMT_IF_LET)
        add_local(s, &v->as.if_let.name.text);
    else if (v->kind == NMF_STMT_FOR)
        add_local(s, &v->as.loop.name.text);
    return false;
}

static void reach(scan_t *s, nmf_ast_type_name_t type)
{
    graph_t *g = s->g;
    if (!type.count || type.count > 2)
        return;
    nmf_text_t scope = type.count == 2 ? type.segments[0].text : (nmf_text_t){0};
    if (nmf_text_is(scope, "virtools"))
        return;
    name_t *n = declaration(g->d->blocks, s->unit, scope, type.segments[type.count - 1].text);
    if (n && n->block && !n->block->info.external)
        add_edge(g, s->node, (size_t)(n->block - g->d->blocks->items));
    else if (n && n->module) {
        if (n->node == SIZE_MAX) {
            size_t unit = s->unit;
            if (scope.size && !nmf_text_is(scope, "file"))
                unit = name_find(g->d->blocks, s->unit, NAME_ALIAS, scope)->to;
            n->node = add_node(g, n->module, NULL, unit);
        }
        if (n->node != SIZE_MAX)
            add_edge(g, s->node, n->node);
    }
}

/* Keys of named arguments name parameters, not anything of the file. */
static void skip_keys(scan_t *s, nmf_ast_arguments_t arguments)
{
    for (size_t i = 0; i < arguments.count; i++) {
        const nmf_ast_expr_t *key = arguments.items[i].key;
        if (key && !nmf_set_add(&s->keys, hash_pointer(key), key))
            s->g->failed = true;
    }
}

static bool scan_item(const nmf_ast_item_t *v, void *user)
{
    scan_t *s = user;
    if (v->kind == NMF_ITEM_NODE) {
        reach(s, v->as.node.type);
        skip_keys(s, v->as.node.arguments);
    }
    for (size_t i = 0; i < sizeof(foreign_items) / sizeof(*foreign_items); i++)
        if (v->kind == foreign_items[i].kind)
            note(s, (offence_t){.what = DECLARES, .word = foreign_items[i].word, .span = v->span});
    return false;
}
static bool scan_expression(const nmf_ast_expr_t *e, void *user)
{
    scan_t *s = user;
    if (e->kind != NMF_EXPR_PATH)
        return false;
    nmf_text_t name = callee(e);
    if (nmf_text_is(name, "object") || nmf_text_is(name, "saved_value") ||
        nmf_text_is(name, "file_id") || nmf_text_is(name, "path"))
        note(s, (offence_t){.what = CALLS, .name = name, .span = e->span});
    for (size_t i = 0; i < e->as.path.count; i++)
        if (e->as.path.postfix[i].kind == NMF_POSTFIX_CALL)
            skip_keys(s, e->as.path.postfix[i].as.call);
    const nmf_text_t *head = &e->as.path.name.text;
    if (nmf_set_find(&s->keys, hash_pointer(e), e) || nmf_set_find(&s->locals, nmf_hash_text(*head), head))
        return false;
    const name_t *external = name_find(s->g->d->blocks, s->unit, NAME_EXTERN, *head);
    if (external)
        note(s, (offence_t){.what = USES, .word = external->what, .name = *head, .span = e->span});
    return false;
}

/* What a node's body instantiates, and the first thing in it that would let
 * it see a document. */
static void scan(graph_t *g, size_t index)
{
    const node_t node = g->nodes[index]; /* The array may move while scanning. */
    nmf_ast_items_t items = node.block ? node.root->as.block.items : node.root->as.module.items;
    scan_t s = {.g = g, .node = index, .unit = node.unit};
    s.locals.same = same_text;
    s.keys.same = same_pointer;
    for (size_t i = 0; !node.block && i < node.root->as.module.parameter_count; i++)
        add_local(&s, &node.root->as.module.parameters[i].name.text);
    const nmf_ast_search_t locals = {
        .item = local_item, .statement = local_statement, .user = &s};
    const nmf_ast_search_t body = {.item = scan_item, .expression = scan_expression, .user = &s};
    nmf_ast_search_items(&locals, items);
    nmf_ast_search_items(&body, items);
    nmf_set_release(&s.locals);
    nmf_set_release(&s.keys);
    g->nodes[index].offence = s.first;
}

static bool report_recursion(graph_t *g, const size_t *members, size_t count)
{
    const node_t *first = NULL, *second = NULL;
    for (size_t i = 0; i < count; i++) {
        const node_t *n = &g->nodes[members[i]];
        if (!n->block)
            continue;
        if (!first || n->block < first->block) {
            second = first;
            first = n;
        } else if (!second || n->block < second->block)
            second = n;
    }
    if (!first)
        return false;
    declaring_t *d = g->d;
    enter(d, first->unit);
    if (second)
        fail(d, first->root->name.span, "Block '%s' instantiates itself through '%s'",
             first->block->info.name, second->block->info.name);
    else
        fail(d, first->root->name.span, "Block '%s' instantiates itself", first->block->info.name);
    return true;
}

/* Tarjan's strongly connected components. A component is complete only
 * after every component it reaches, so a module learns here whether what it
 * instantiates would bring a document in. */
static void component(graph_t *g, size_t v)
{
    g->nodes[v].index = g->nodes[v].low = ++g->counter;
    g->stack[g->depth++] = v;
    g->nodes[v].on_stack = true;
    bool self = false;
    for (size_t i = 0; i < g->nodes[v].edge_count && !g->d->st->failed; i++) {
        size_t w = g->nodes[v].edges[i];
        self |= w == v;
        if (!g->nodes[w].index) {
            component(g, w);
            if (g->nodes[w].low < g->nodes[v].low)
                g->nodes[v].low = g->nodes[w].low;
        } else if (g->nodes[w].on_stack && g->nodes[w].index < g->nodes[v].low)
            g->nodes[v].low = g->nodes[w].index;
    }
    if (g->d->st->failed || g->nodes[v].low != g->nodes[v].index)
        return;
    size_t bottom = g->depth;
    do
        g->nodes[g->stack[--bottom]].on_stack = false;
    while (g->stack[bottom] != v);
    const size_t *members = &g->stack[bottom];
    size_t count = g->depth - bottom;
    if ((count > 1 || self) && report_recursion(g, members, count))
        return;
    const node_t *culprit = NULL;
    for (size_t i = 0; i < count && !culprit; i++) {
        const node_t *m = &g->nodes[members[i]];
        if (!m->block && m->offence.what != CLEAN)
            culprit = m;
        for (size_t j = 0; !m->block && !culprit && j < m->edge_count; j++)
            culprit = g->nodes[m->edges[j]].culprit;
    }
    for (size_t i = 0; i < count; i++)
        if (!g->nodes[members[i]].block)
            g->nodes[members[i]].culprit = culprit;
    g->depth = bottom;
}

static void report_closed(declaring_t *d, const node_t *n, const node_t *culprit)
{
    nmf_buffer_t text = {0};
    offence_text(&text, culprit ? &culprit->offence : &n->offence);
    const char *what = text.data ? text.data : "see a document";
    enter(d, n->unit);
    if (culprit)
        fail(d, n->root->name.span,
             "Block '%s' is not closed: module '%s', which it instantiates, would %s inside it",
             n->block->info.name, culprit->root->name.text.data, what);
    else
        fail(d, n->offence.span, "A block definition is closed: it cannot %s", what);
    free(text.data);
}

static bool closed_and_acyclic(declaring_t *d)
{
    graph_t g = {.d = d};
    size_t blocks = d->blocks->count;
    for (size_t i = 0; i < blocks && !g.failed; i++)
        add_node(&g, d->blocks->items[i].root, &d->blocks->items[i], d->blocks->items[i].unit);
    /* Modules join as they are reached, and are scanned in their turn. */
    for (size_t i = 0; i < g.count && !g.failed; i++)
        if (!g.nodes[i].block || !g.nodes[i].block->info.external)
            scan(&g, i);
    /* A definition's own body first, then recursion, then what the modules
     * it instantiates would bring in. */
    for (size_t i = 0; i < blocks && !g.failed && !d->st->failed; i++)
        if (!g.nodes[i].block->info.external && g.nodes[i].offence.what != CLEAN)
            report_closed(d, &g.nodes[i], NULL);
    if (!g.failed && !d->st->failed && !(g.stack = malloc((g.count + 1) * sizeof(*g.stack))))
        g.failed = true;
    for (size_t i = 0; i < blocks && !g.failed && !d->st->failed; i++)
        if (!g.nodes[i].block->info.external && !g.nodes[i].index)
            component(&g, i);
    for (size_t i = 0; i < blocks && !g.failed && !d->st->failed; i++) {
        const node_t *n = &g.nodes[i];
        const node_t *culprit = NULL;
        for (size_t j = 0; !n->block->info.external && !culprit && j < n->edge_count; j++)
            culprit = g.nodes[n->edges[j]].culprit;
        if (culprit)
            report_closed(d, n, culprit);
    }
    for (size_t i = 0; i < g.count; i++)
        free(g.nodes[i].edges);
    free(g.nodes);
    free(g.stack);
    if (g.failed)
        out_of_memory(d);
    return !d->st->failed;
}

/* ---- Declaring all ----------------------------------------------------- */

bool nmf_blocks_declare(nmf_static_t *st, nmf_static_scope_t *globals,
                        const nmf_sources_t *sources, nmf_blocks_t *out)
{
    declaring_t d = {.st = st, .globals = globals, .sources = sources, .blocks = out};
    *out = (nmf_blocks_t){0};
    size_t total = 0;
    for (size_t unit = 0; unit < sources->count; unit++)
        for (size_t i = 0; i < sources->units[unit].tree->root_count; i++)
            total += sources->units[unit].tree->roots[i]->kind == NMF_ROOT_BLOCK;
    if (!total)
        return true;
    out->items = allocate(&d, total * sizeof(*out->items));
    if (!out->items || !index_names(&d))
        return false;
    for (size_t unit = 0; unit < sources->count && !st->failed; unit++) {
        const nmf_ast_t *tree = sources->units[unit].tree;
        enter(&d, unit);
        for (size_t i = 0; i < tree->root_count && !st->failed; i++) {
            if (tree->roots[i]->kind != NMF_ROOT_BLOCK)
                continue;
            nmf_block_t *block = &out->items[out->count++];
            *block = (nmf_block_t){.root = tree->roots[i], .unit = unit};
            declare(&d, block);
        }
    }
    return !st->failed && one_prototype_per_guid(&d) && closed_and_acyclic(&d);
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
