/* The building blocks sources declare: what each declaration says, and the
 * checks it passes without a host (§3.10.5). */
#include "block.h"

#include "../model/behavior_flags.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

typedef struct declaring {
    nmf_static_t *st;
    nmf_static_scope_t *globals;
    const nmf_sources_t *sources;
    nmf_blocks_t *blocks;
} declaring_t;

#define fail(d, span, ...) nmf_static_fail((d)->st, (span), __VA_ARGS__)

static bool same(nmf_text_t a, nmf_text_t b)
{
    return a.size == b.size && !memcmp(a.data, b.data, a.size);
}
static bool named(nmf_text_t text, const char *word)
{
    return text.size == strlen(word) && !memcmp(text.data, word, text.size);
}
static bool same_text(const char *a, const char *b)
{
    return a == b || (a && b && !strcmp(a, b));
}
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

static const nmf_ast_attribute_t *attribute(const nmf_ast_root_t *root, const char *name)
{
    for (size_t i = 0; i < root->attribute_count; i++)
        if (!strcmp(root->attributes[i].name.text.data, name))
            return &root->attributes[i];
    return NULL;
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
        while (item->kind == NMF_VALUE_STRING && words[w].text && !named(item->as.text, words[w].text))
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
        if (block->info.slots[NMF_LANE_TARGET]) {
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

static bool slot_lane(const nmf_ast_item_t *v, nmf_lane_t *lane, bool *setting)
{
    if (v->kind != NMF_ITEM_PORT)
        return false;
    *setting = false;
    switch (v->as.port.lane) {
    case NMF_PORT_IN:
        *lane = v->as.port.pulse ? NMF_LANE_IN : NMF_LANE_PIN;
        break;
    case NMF_PORT_OUT:
        *lane = v->as.port.pulse ? NMF_LANE_OUT : NMF_LANE_POUT;
        break;
    case NMF_PORT_LOCAL:
        *lane = NMF_LANE_LOCAL;
        break;
    case NMF_PORT_SETTING:
        *lane = NMF_LANE_LOCAL;
        *setting = true;
        break;
    case NMF_PORT_TARGET:
        *lane = NMF_LANE_TARGET;
        break;
    }
    return true;
}

/* A static value's literal, when it is one. */
static const nmf_ast_value_t *literal_of(const nmf_ast_expr_t *e)
{
    return e && e->kind == NMF_EXPR_VALUE ? e->as.value : NULL;
}
/* A constructor that names saved data: object(...) or saved_value(...). */
static bool saved_reference(const nmf_ast_expr_t *e)
{
    return e && e->kind == NMF_EXPR_PATH && e->as.path.count == 1 &&
           e->as.path.postfix[0].kind == NMF_POSTFIX_CALL &&
           (named(e->as.path.name.text, "object") || named(e->as.path.name.text, "saved_value"));
}

/* A default of a type the language has a word for has a value of that type;
 * those of the host's types are checked against the host. */
static bool typed_default(declaring_t *d, nmf_text_t type, const nmf_ast_expr_t *value,
                          nmf_span_t span)
{
    const nmf_ast_value_t *v = literal_of(value);
    int64_t n;
    bool b;
    nmf_text_t s;
    if (named(type, "int") && !(nmf_static_int(value, &n) && n >= INT32_MIN && n <= INT32_MAX)) {
        fail(d, span, "A default of type int is an integer of 32 bits");
        return false;
    }
    if (named(type, "bool") && !nmf_static_bool(value, &b)) {
        fail(d, span, "A default of type bool is true or false");
        return false;
    }
    if (named(type, "str") && !nmf_static_string(value, &s)) {
        fail(d, span, "A default of type str is a string");
        return false;
    }
    if (named(type, "float")) {
        double x = !v                               ? NAN
                   : v->kind == NMF_VALUE_UNSIGNED ? (double)v->as.unsigned_integer
                   : v->kind == NMF_VALUE_SIGNED   ? (double)v->as.signed_integer
                   : v->kind == NMF_VALUE_REAL     ? v->as.real
                                                   : NAN;
        if (!isfinite((float)x)) {
            fail(d, span, "A default of type float is a finite number");
            return false;
        }
    }
    return true;
}

static bool slots(declaring_t *d, nmf_block_t *block)
{
    nmf_ast_items_t items = block->root->as.block.items;
    nmf_static_scope_t *globals = &d->globals[block->unit];
    for (size_t i = 0; i < items.count; i++) {
        nmf_lane_t lane;
        bool setting;
        if (slot_lane(items.data[i], &lane, &setting))
            block->info.slots[lane]++;
    }
    if (block->info.slots[NMF_LANE_TARGET] > 1) {
        fail(d, block->root->name.span, "Block '%s' has more than one target",
             block->root->name.text.data);
        return false;
    }
    for (size_t lane = 0; lane < NMF_LANES; lane++) {
        block->slots[lane] = allocate(d, block->info.slots[lane] * sizeof(nmf_block_slot_t));
        if (!block->slots[lane])
            return false;
    }
    size_t filled[NMF_LANES] = {0};
    for (size_t i = 0; i < items.count; i++) {
        const nmf_ast_item_t *v = items.data[i];
        nmf_lane_t lane;
        bool setting;
        if (!slot_lane(v, &lane, &setting))
            continue;
        nmf_block_slot_t *slot = &block->slots[lane][filled[lane]++];
        *slot = (nmf_block_slot_t){.name = v->as.port.name.text.data, .setting = setting};
        if (!v->as.port.pulse)
            slot->type = v->as.port.type.text.data;
        /* A definition's slots are the ports of its graph: one name each. */
        for (size_t j = 0; !block->info.external && j < i; j++) {
            nmf_lane_t other;
            bool unused;
            if (slot_lane(items.data[j], &other, &unused) &&
                same(items.data[j]->as.port.name.text, v->as.port.name.text)) {
                fail(d, v->as.port.name.span, "'%s' is declared twice in this block", slot->name);
                return false;
            }
        }
        if (!v->as.port.value)
            continue;
        if (lane == NMF_LANE_TARGET) {
            fail(d, v->as.port.value->span,
                 "A block's target has no default; what it targets is set where a node is made");
            return false;
        }
        const nmf_ast_expr_t *value = nmf_static_eval(d->st, globals, v->as.port.value, 0);
        if (d->st->failed)
            return false;
        if (saved_reference(value)) {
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
    }
    /* A target makes a block targetable, and its type names the class. */
    if (block->info.slots[NMF_LANE_TARGET]) {
        block->info.flags |= NMF_BEHAVIOR_TARGETABLE;
        block->info.compatible_class = block->slots[NMF_LANE_TARGET][0].type;
    }
    return true;
}

/* ---- Definitions ------------------------------------------------------- */

typedef struct offence {
    const nmf_ast_item_t *item;
    const nmf_ast_expr_t *expression;
} offence_t;

static bool foreign_item(const nmf_ast_item_t *v, void *user)
{
    switch (v->kind) {
    case NMF_ITEM_REF:
    case NMF_ITEM_EXTERN_OBJECT:
    case NMF_ITEM_EXTERN_ARRAY:
    case NMF_ITEM_DELETE:
    case NMF_ITEM_DELETE_REGION:
    case NMF_ITEM_REPLACE:
    case NMF_ITEM_GENERATED:
    case NMF_ITEM_CLOCK_WAVE:
        ((offence_t *)user)->item = v;
        return true;
    default:
        return false;
    }
}
static bool foreign_expression(const nmf_ast_expr_t *e, void *user)
{
    if (e->kind != NMF_EXPR_PATH || !e->as.path.count ||
        e->as.path.postfix[0].kind != NMF_POSTFIX_CALL ||
        !(named(e->as.path.name.text, "object") || named(e->as.path.name.text, "file_id") ||
          named(e->as.path.name.text, "path")))
        return false;
    ((offence_t *)user)->expression = e;
    return true;
}
static const char *item_word(nmf_item_kind_t kind)
{
    switch (kind) {
    case NMF_ITEM_REF:
        return "a ref";
    case NMF_ITEM_EXTERN_OBJECT:
        return "an extern object";
    case NMF_ITEM_EXTERN_ARRAY:
        return "an extern array";
    case NMF_ITEM_REPLACE:
        return "a replace";
    case NMF_ITEM_GENERATED:
        return "a generated region";
    case NMF_ITEM_CLOCK_WAVE:
        return "a clock wave";
    default:
        return "a delete";
    }
}

/* A definition sees only its own slots and declarations: nothing of a
 * document, which its instances may be put in any of. */
static bool closed(declaring_t *d, const nmf_block_t *block)
{
    offence_t found = {0};
    const nmf_ast_search_t search = {
        .item = foreign_item, .expression = foreign_expression, .user = &found};
    if (!nmf_ast_search_items(&search, block->root->as.block.items))
        return true;
    if (found.item)
        fail(d, found.item->span, "A block definition is closed: it cannot declare %s",
             item_word(found.item->kind));
    else
        fail(d, found.expression->span,
             "A block definition is closed: it cannot name a saved object with %s(...)",
             found.expression->as.path.name.text.data);
    return false;
}

static bool message_handler(const nmf_ast_item_t *v, void *user)
{
    (void)user;
    const nmf_ast_expr_t *e = v->kind == NMF_ITEM_HANDLER ? v->as.handler.event : NULL;
    return e && e->kind == NMF_EXPR_PATH && e->as.path.count &&
           e->as.path.postfix[0].kind == NMF_POSTFIX_CALL && named(e->as.path.name.text, "message");
}

/* ---- Names ------------------------------------------------------------- */

static size_t imported(const nmf_sources_t *sources, size_t unit, nmf_text_t alias, bool *found)
{
    for (size_t i = 0; i < sources->import_count; i++)
        if (sources->imports[i].from == unit && named(alias, sources->imports[i].alias)) {
            *found = true;
            return sources->imports[i].to;
        }
    *found = false;
    return 0;
}

const nmf_block_t *nmf_blocks_find(const nmf_blocks_t *blocks, const nmf_sources_t *sources,
                                   size_t unit, nmf_text_t scope, nmf_text_t name)
{
    if (scope.size && !named(scope, "file")) {
        bool found;
        unit = imported(sources, unit, scope, &found);
        if (!found)
            return NULL;
    }
    for (size_t i = 0; i < blocks->count; i++)
        if (blocks->items[i].unit == unit && same(blocks->items[i].root->name.text, name))
            return &blocks->items[i];
    return NULL;
}

static const nmf_ast_root_t *module_of(const nmf_sources_t *sources, size_t unit, nmf_text_t name)
{
    const nmf_ast_t *tree = sources->units[unit].tree;
    for (size_t i = 0; i < tree->root_count; i++)
        if (tree->roots[i]->kind == NMF_ROOT_MODULE && same(tree->roots[i]->name.text, name))
            return tree->roots[i];
    return NULL;
}

/* A declaration's name is its own in the file that declares it. */
static bool unique(declaring_t *d, const nmf_block_t *block)
{
    nmf_text_t name = block->root->name.text;
    bool twice = module_of(d->sources, block->unit, name) != NULL;
    for (size_t i = 0; !twice && &d->blocks->items[i] != block; i++)
        twice = d->blocks->items[i].unit == block->unit && same(d->blocks->items[i].root->name.text, name);
    if (twice)
        fail(d, block->root->name.span, "'%s' is declared twice in this file", name.data);
    return !twice;
}

/* ---- Recursion --------------------------------------------------------- */

typedef struct reach {
    declaring_t *d;
    bool *edges; /* edges[from * count + to]: definition `from` instantiates `to`. */
    size_t from;
    const nmf_ast_root_t **modules; /* Visited from `from`. */
    size_t module_count, module_capacity;
    bool failed;
} reach_t;

static void reach_items(reach_t *r, size_t unit, nmf_ast_items_t items, unsigned depth);

static void reach_node(reach_t *r, size_t unit, nmf_ast_type_name_t type, unsigned depth)
{
    if (!type.count || type.count > 2)
        return;
    nmf_text_t scope = type.count == 2 ? type.segments[0].text : (nmf_text_t){0};
    nmf_text_t leaf = type.segments[type.count - 1].text;
    if (named(scope, "virtools"))
        return;
    const nmf_blocks_t *blocks = r->d->blocks;
    const nmf_block_t *block = nmf_blocks_find(blocks, r->d->sources, unit, scope, leaf);
    if (block) {
        if (!block->info.external)
            r->edges[r->from * blocks->count + (size_t)(block - blocks->items)] = true;
        return;
    }
    size_t target = unit;
    bool found = true;
    if (scope.size && !named(scope, "file"))
        target = imported(r->d->sources, unit, scope, &found);
    const nmf_ast_root_t *module = found ? module_of(r->d->sources, target, leaf) : NULL;
    if (!module || depth > 64)
        return;
    for (size_t i = 0; i < r->module_count; i++)
        if (r->modules[i] == module)
            return;
    if (r->module_count == r->module_capacity) {
        size_t capacity = r->module_capacity ? r->module_capacity * 2 : 8;
        const nmf_ast_root_t **grown = realloc(r->modules, capacity * sizeof(*grown));
        if (!grown) {
            r->failed = true;
            return;
        }
        r->modules = grown;
        r->module_capacity = capacity;
    }
    r->modules[r->module_count++] = module;
    reach_items(r, target, module->as.module.items, depth + 1);
}

static void reach_items(reach_t *r, size_t unit, nmf_ast_items_t items, unsigned depth)
{
    for (size_t i = 0; i < items.count && !r->failed; i++) {
        const nmf_ast_item_t *v = items.data[i];
        nmf_ast_items_t children;
        if (v->kind == NMF_ITEM_NODE)
            reach_node(r, unit, v->as.node.type, depth);
        else if (nmf_ast_item_children(v, &children))
            reach_items(r, unit, children, depth);
    }
}

/* The first definition on a cycle through `at`, or `count` for none. */
static size_t cycle(const bool *edges, size_t count, size_t at, unsigned char *colour,
                    size_t *next)
{
    colour[at] = 1;
    for (size_t to = 0; to < count; to++) {
        if (!edges[at * count + to])
            continue;
        if (colour[to] == 1) {
            *next = to;
            return at;
        }
        if (!colour[to]) {
            size_t found = cycle(edges, count, to, colour, next);
            if (found < count)
                return found;
        }
    }
    colour[at] = 2;
    return count;
}

static bool acyclic(declaring_t *d)
{
    size_t count = d->blocks->count;
    if (!count)
        return true;
    bool *edges = calloc(count * count, sizeof(*edges));
    unsigned char *colour = calloc(count, 1);
    reach_t r = {.d = d, .edges = edges};
    r.failed = !edges || !colour;
    for (size_t i = 0; i < count && !r.failed; i++) {
        const nmf_block_t *block = &d->blocks->items[i];
        if (block->info.external)
            continue;
        r.from = i;
        r.module_count = 0;
        reach_items(&r, block->unit, block->root->as.block.items, 0);
    }
    size_t at = count, next = 0;
    for (size_t i = 0; i < count && at == count && !r.failed; i++)
        if (!colour[i])
            at = cycle(edges, count, i, colour, &next);
    free(r.modules);
    free(edges);
    free(colour);
    if (r.failed) {
        out_of_memory(d);
        return false;
    }
    if (at == count)
        return true;
    const nmf_block_t *block = &d->blocks->items[next];
    enter(d, block->unit);
    if (at == next)
        fail(d, block->root->name.span, "Block '%s' instantiates itself", block->info.name);
    else
        fail(d, block->root->name.span, "Block '%s' instantiates itself through '%s'",
             block->info.name, d->blocks->items[at].info.name);
    return false;
}

/* ---- One prototype per guid -------------------------------------------- */

static const char *const lane_words[NMF_LANES] = {"in",   "out",           "pin",
                                                  "pout", "local and setting", "target"};

/* What two extern blocks of one guid first differ in; NULL for nothing. */
static const char *difference(const nmf_block_t *a, const nmf_block_t *b, nmf_buffer_t *text)
{
    if (strcmp(a->info.name, b->info.name))
        return "their names";
    if (a->info.version != b->info.version)
        return "their versions";
    if (!same_text(a->info.compatible_class, b->info.compatible_class))
        return "their compatible classes";
    if (a->info.flags != b->info.flags)
        return "their behavior flags";
    for (size_t lane = 0; lane < NMF_LANES; lane++) {
        bool differs = a->info.slots[lane] != b->info.slots[lane];
        for (size_t i = 0; !differs && i < a->info.slots[lane]; i++) {
            const nmf_block_slot_t *s = &a->slots[lane][i], *t = &b->slots[lane][i];
            differs = strcmp(s->name, t->name) || !same_text(s->type, t->type) ||
                      !same_text(s->value, t->value) || s->setting != t->setting;
        }
        if (differs) {
            nmf_printf(text, "their %s slots", lane_words[lane]);
            return text->data ? text->data : "their slots";
        }
    }
    return NULL;
}

static bool one_prototype_per_guid(declaring_t *d)
{
    for (size_t j = 0; j < d->blocks->count; j++) {
        const nmf_block_t *b = &d->blocks->items[j];
        for (size_t i = 0; i < j; i++) {
            const nmf_block_t *a = &d->blocks->items[i];
            if (a->info.guid.d1 != b->info.guid.d1 || a->info.guid.d2 != b->info.guid.d2)
                continue;
            const nmf_ast_attribute_t *guid = attribute(b->root, "guid");
            enter(d, b->unit);
            if (!a->info.external || !b->info.external) {
                fail(d, guid->value->span,
                     "Blocks '%s' and '%s' have the same guid; a block definition is a "
                     "prototype of its own",
                     a->info.name, b->info.name);
                return false;
            }
            nmf_buffer_t text = {0};
            const char *differs = difference(a, b, &text);
            if (differs)
                fail(d, guid->value->span,
                     "Blocks '%s' and '%s' have the same guid but differ in %s", a->info.name,
                     b->info.name, differs);
            free(text.data);
            if (differs)
                return false;
        }
    }
    return true;
}

/* ---- Declaring --------------------------------------------------------- */

static bool declare(declaring_t *d, nmf_block_t *block)
{
    const nmf_ast_root_t *root = block->root;
    block->info.name = root->name.text.data;
    /* As the caller named it, without the virtual root of sources in memory. */
    const char *path = d->sources->units[block->unit].path;
    block->info.path = path && path[0] == '/' ? path + 1 : path;
    block->info.external = root->as.block.external;
    if (!unique(d, block) || !slots(d, block) || !identity(d, block))
        return false;
    if (block->info.external)
        return true;
    if (!closed(d, block))
        return false;
    const nmf_ast_search_t receives = {.item = message_handler};
    if (nmf_ast_search_items(&receives, root->as.block.items))
        block->info.flags |= NMF_BEHAVIOR_MESSAGE_RECEIVER;
    return true;
}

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
    if (!out->items)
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
    return !st->failed && one_prototype_per_guid(&d) && acyclic(&d);
}

/* ---- What the public interface gives ----------------------------------- */

void nmf_block_describe(const nmf_block_t *block, nmf_block_info_t *out)
{
    if (!out)
        return;
    *out = block ? block->info : (nmf_block_info_t){0};
}

bool nmf_block_slot(const nmf_block_t *block, nmf_lane_t lane, size_t index, nmf_block_slot_t *out)
{
    if (!block || !out || (unsigned)lane >= NMF_LANES || index >= block->info.slots[lane])
        return false;
    *out = block->slots[lane][index];
    return true;
}
