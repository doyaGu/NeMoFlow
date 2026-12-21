#include "value_names.h"
#include "../language/literal.h"

#include <stdlib.h>
#include <string.h>

static bool same_text(nmf_text_t a, const char *b)
{
    const size_t size = strlen(b);
    return a.size == size && !memcmp(a.data, b, size);
}

static bool letter(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }
static bool digit(char c) { return c >= '0' && c <= '9'; }
static char upper(char c) { return c >= 'a' && c <= 'z' ? (char)(c - 'a' + 'A') : c; }
static char lower(char c) { return c >= 'A' && c <= 'Z' ? (char)(c - 'A' + 'a') : c; }

/* Words of a text, each with its first letter upper case: Menu_Load and
 * "Menu Load" are MenuLoad. A first word all in capitals is lower case when
 * `first_lower`, as is the first letter of any other first word. */
static void camel(nmf_buffer_t *out, nmf_text_t text, bool first_lower)
{
    bool start = true, first = true;
    for (size_t i = 0; i < text.size; i++) {
        const char c = text.data[i];
        if (!letter(c) && !digit(c)) {
            start = true;
            continue;
        }
        if (start && first && first_lower) {
            size_t end = i;
            bool capitals = true;
            while (end < text.size && (letter(text.data[end]) || digit(text.data[end]))) {
                capitals = capitals && !(text.data[end] >= 'a' && text.data[end] <= 'z');
                end++;
            }
            for (size_t k = i; k < end; k++) {
                const char w = capitals || k == i ? lower(text.data[k]) : text.data[k];
                nmf_append(out, &w, 1);
            }
            i = end - 1;
            start = first = false;
            continue;
        }
        const char w = start ? upper(c) : c;
        nmf_append(out, &w, 1);
        start = first = false;
    }
}

/* A string a value is written as: "text", or key("text"), message("text")
 * or object("text"); `rank` says which, the most telling first. */
static bool constant_text(const nmf_ast_expr_t *e, nmf_text_t *text, int *rank)
{
    if (!e)
        return false;
    if (e->kind == NMF_EXPR_VALUE && e->as.value && e->as.value->kind == NMF_VALUE_STRING) {
        *text = e->as.value->as.text;
        *rank = 3;
        return true;
    }
    if (e->kind != NMF_EXPR_PATH || e->as.path.base || e->as.path.count != 1 ||
        e->as.path.postfix[0].kind != NMF_POSTFIX_CALL || e->as.path.postfix[0].as.call.count != 1)
        return false;
    const nmf_ast_argument_t *argument = &e->as.path.postfix[0].as.call.items[0];
    const nmf_ast_expr_t *value = argument->value;
    if (argument->key || !value || value->kind != NMF_EXPR_VALUE || !value->as.value ||
        value->as.value->kind != NMF_VALUE_STRING)
        return false;
    static const char *const kinds[] = {"key", "message", "object"};
    for (int i = 0; i < 3; i++)
        if (same_text(e->as.path.name.text, kinds[i])) {
            *text = value->as.value->as.text;
            *rank = i;
            return true;
        }
    return false;
}

/* What a node of a block does, as the start of a name: the block's name
 * written as a word, or a shorter verb for blocks met often. */
static void stem(nmf_buffer_t *out, nmf_text_t block)
{
    static const char *const verbs[][2] = {
        {"getObjectByName", "find"}, {"sendMessage", "send"},         {"keyEvent", "onKey"},
        {"activateScript", "activate"}, {"deactivateScript", "deactivate"}, {"wavePlayer", "play"},
        {"identity", "set"},           {"binarySwitch", "if"},
    };
    nmf_buffer_t word = {0};
    camel(&word, block, true);
    for (size_t i = 0; !word.failed && i < sizeof verbs / sizeof *verbs; i++)
        if (same_text((nmf_text_t){word.data, word.size}, verbs[i][0])) {
            nmf_append(out, verbs[i][1], strlen(verbs[i][1]));
            free(word.data);
            return;
        }
    nmf_append(out, word.data, word.size);
    out->failed = out->failed || word.failed;
    free(word.data);
}

/* The name without a number after it that a decompile gave it. */
static nmf_text_t unnumbered(nmf_text_t name)
{
    size_t end = name.size;
    while (end && digit(name.data[end - 1]))
        end--;
    if (end < name.size && end > 1 && name.data[end - 1] == '_')
        name.size = end - 1;
    return name;
}

/* Whether a node is called by its block's own name: the file's name for it
 * is the block's, or "Op" for an Op node, and the decompile wrote that, with
 * any number after it, or a name after its operation. */
/* The name the file gives a node: its symbol unless it says otherwise. */
static bool saved_name(const nmf_ast_record_t *record, nmf_text_t *saved)
{
    if (!record->raw_name) {
        *saved = record->symbol.text;
        return true;
    }
    *saved = record->raw_name->as.text;
    return record->raw_name->kind == NMF_VALUE_STRING;
}

static bool block_named(const nmf_ast_record_t *record, bool *op)
{
    nmf_text_t saved;
    if (!same_text(record->object.text, "node") || !record->type.count || !saved_name(record, &saved))
        return false;
    const nmf_text_t block = record->type.segments[record->type.count - 1].text;
    *op = same_text(saved, "Op");
    return *op || (saved.size == block.size && !memcmp(saved.data, block.data, saved.size));
}

/* A node the decompile still calls by its block's name, perhaps with a
 * number after it. */
static bool decompile_named(const nmf_ast_record_t *record)
{
    const nmf_text_t own = unnumbered(record->symbol.text);
    nmf_text_t saved;
    saved_name(record, &saved);
    if (own.size != saved.size)
        return false;
    for (size_t i = 0; i < own.size; i++)
        if (own.data[i] != saved.data[i] && !(own.data[i] == '_' && (saved.data[i] == ' ' || saved.data[i] == '-')))
            return false;
    return true;
}

/* What a node's target, its first input or its first output reads or
 * writes: a name another record goes by, the last of a path. `rank` says
 * which, the most telling first. */
typedef struct read_name {
    const nmf_ast_record_t *node;
    nmf_text_t name;
    int rank;
} read_name_t;

typedef struct naming {
    nmf_arena_t *arena;
    read_name_t *reads;
    size_t read_count, read_capacity;
    /* Records an edited source has named, in address order. */
    const nmf_ast_record_t **named;
    size_t named_count;
    bool failed;
} naming_t;

static int address_order(const void *a, const void *b)
{
    const uintptr_t x = (uintptr_t)*(const nmf_ast_record_t *const *)a,
                    y = (uintptr_t)*(const nmf_ast_record_t *const *)b;
    return x < y ? -1 : x > y;
}

static bool named_already(const naming_t *n, const nmf_ast_record_t *record)
{
    return n->named_count &&
           bsearch(&record, n->named, n->named_count, sizeof(*n->named), address_order) != NULL;
}

/* A name worth taking: not o_N, not one with a number after it, not a
 * port's. */
static bool telling(nmf_text_t name)
{
    static const char *const vague[] = {"res", "In", "Out", "Target", "self"};
    if (name.size < 3 || (name.data[0] == 'o' && name.data[1] == '_') || unnumbered(name).size != name.size)
        return false;
    for (size_t i = 0; i < sizeof vague / sizeof *vague; i++)
        if (same_text(name, vague[i]))
            return false;
    return true;
}

/* The lane of a port of a node, `node.lane[0]`; NULL for anything else. */
static const nmf_text_t *first_port(const nmf_ast_expr_t *e)
{
    if (!e || e->kind != NMF_EXPR_PATH || e->as.path.base || e->as.path.count != 1 ||
        e->as.path.postfix[0].kind != NMF_POSTFIX_PORT)
        return NULL;
    const nmf_ast_expr_t *index = e->as.path.postfix[0].as.port.index;
    if (!index || index->kind != NMF_EXPR_VALUE || !index->as.value ||
        index->as.value->kind != NMF_VALUE_UNSIGNED || index->as.value->as.unsigned_integer)
        return NULL;
    return &e->as.path.postfix[0].as.port.lane.text;
}

/* The name a link end goes by: a quoted name, or the last name of a path
 * of names; an empty text for a port or anything else. */
static nmf_text_t end_name(const nmf_ast_expr_t *e)
{
    if (e && e->kind == NMF_EXPR_VALUE && e->as.value && e->as.value->kind == NMF_VALUE_STRING)
        return e->as.value->as.text;
    if (!e || e->kind != NMF_EXPR_PATH || e->as.path.base)
        return (nmf_text_t){0};
    nmf_text_t name = e->as.path.name.text;
    for (size_t i = 0; i < e->as.path.count; i++) {
        if (e->as.path.postfix[i].kind != NMF_POSTFIX_MEMBER)
            return (nmf_text_t){0};
        name = e->as.path.postfix[i].as.member.text;
    }
    return name;
}

static void note_read(naming_t *n, const nmf_ast_record_t *records, size_t count, const nmf_ast_item_t *link)
{
    const nmf_ast_expr_t *from = link->as.connect.from, *to = link->as.connect.to;
    const nmf_text_t *in = first_port(to), *out = first_port(from);
    int rank;
    nmf_text_t name, node_name;
    if (in && (same_text(*in, "target") || same_text(*in, "pin"))) {
        rank = same_text(*in, "target") ? 0 : 1;
        name = end_name(from);
        node_name = to->as.path.name.text;
    } else if (out && same_text(*out, "pout")) {
        rank = 2;
        name = end_name(to);
        node_name = from->as.path.name.text;
    } else {
        return;
    }
    if (!telling(name))
        return;
    bool has_alnum = false;
    for (size_t i = 0; i < name.size; i++)
        if (letter(name.data[i]) || digit(name.data[i])) {
            has_alnum = true;
            break;
        }
    if (!has_alnum)
        return;
    const nmf_ast_record_t *node = NULL;
    for (size_t i = 0; i < count && !node; i++)
        if (records[i].symbol.text.size == node_name.size &&
            !memcmp(records[i].symbol.text.data, node_name.data, node_name.size))
            node = &records[i];
    if (!node)
        return;
    for (size_t i = 0; i < n->read_count; i++)
        if (n->reads[i].node == node) {
            if (rank < n->reads[i].rank)
                n->reads[i] = (read_name_t){node, name, rank};
            return;
        }
    if (n->read_count == n->read_capacity) {
        const size_t grown = n->read_capacity ? 2 * n->read_capacity : 64;
        read_name_t *reads = realloc(n->reads, grown * sizeof(*reads));
        if (!reads) {
            n->failed = true;
            return;
        }
        n->reads = reads;
        n->read_capacity = grown;
    }
    n->reads[n->read_count++] = (read_name_t){node, name, rank};
}

static void note_reads(naming_t *n, const nmf_ast_record_t *records, size_t count)
{
    for (size_t i = 0; i < count; i++) {
        const nmf_ast_item_t *item = records[i].item;
        if (item && item->kind == NMF_ITEM_CONNECT)
            note_read(n, records, count, item);
        if (item && item->kind == NMF_ITEM_GRAPH)
            note_reads(n, item->as.graph.records, item->as.graph.record_count);
    }
}

/* Name a node the decompile still calls by its block's name after what its
 * target or first input reads, or else what its first output writes. */
static nmf_text_t propose_read(const nmf_ast_record_t *record, uint32_t identity, void *context, bool *given)
{
    naming_t *n = context;
    *given = false;
    bool op = false;
    if (!identity || named_already(n, record) || !block_named(record, &op) || op || !decompile_named(record))
        return (nmf_text_t){0};
    for (size_t i = 0; i < n->read_count; i++) {
        if (n->reads[i].node != record)
            continue;
        nmf_buffer_t name = {0};
        stem(&name, record->type.segments[record->type.count - 1].text);
        nmf_buffer_t words = {0};
        camel(&words, n->reads[i].name, false);
        size_t keep = words.size;
        for (size_t k = 1; keep > 32 && k < words.size; k++)
            if (k >= 24 && words.data[k] >= 'A' && words.data[k] <= 'Z')
                keep = k;
        nmf_append(&name, words.data, keep < words.size ? keep : words.size);
        nmf_text_t result = {0};
        if (name.failed || words.failed)
            n->failed = true;
        else if (words.size && nmf_literal_plain_name((nmf_text_t){name.data, name.size}))
            result = nmf_arena_text(n->arena, name.data, name.size);
        free(words.data);
        free(name.data);
        return result;
    }
    return (nmf_text_t){0};
}

static nmf_text_t propose(const nmf_ast_record_t *record, uint32_t identity, void *context, bool *given)
{
    naming_t *n = context;
    nmf_arena_t *arena = n->arena;
    *given = false;
    if (!identity || named_already(n, record))
        return (nmf_text_t){0};
    nmf_buffer_t name = {0};
    const nmf_ast_item_t *item = record->item;
    if (item && item->kind == NMF_ITEM_CONNECT) {
        /* A link the decompile names only by its file ID, because it waits
         * or runs beside another: wait and its frames, or now. */
        const nmf_text_t own = item->as.connect.name.text;
        if (own.size < 6 || memcmp(own.data, "edge_", 5) || unnumbered(own).size != 4)
            return (nmf_text_t){0};
        uint64_t frames = 0;
        const nmf_ast_value_t *delays = item->as.connect.delays;
        for (size_t i = 0; delays && delays->kind == NMF_VALUE_RECORD && i < delays->as.record.count; i++) {
            const nmf_ast_field_t *field = &delays->as.record.fields[i];
            if (same_text(field->key, "initial_delay") && field->value && field->value->kind == NMF_VALUE_UNSIGNED)
                frames = field->value->as.unsigned_integer;
        }
        if (!frames)
            return nmf_arena_text(arena, "now", 3);
        nmf_printf(&name, "wait%llu", (unsigned long long)frames);
    } else if (item && item->kind == NMF_ITEM_OPERATION) {
        /* An operation the decompile could name only by its file ID. */
        if (record->symbol.text.size < 3 || memcmp(record->symbol.text.data, "o_", 2))
            return (nmf_text_t){0};
        camel(&name, item->as.operation.operation.name.text, true);
    } else {
        bool op = false;
        if (!block_named(record, &op) || (!op && !decompile_named(record)))
            return (nmf_text_t){0};
        const nmf_text_t block = record->type.segments[record->type.count - 1].text;
        nmf_text_t value = {0};
        int best = 4;
        for (size_t i = 0; i < record->pin_value_count; i++) {
            nmf_text_t text;
            int rank;
            if (constant_text(record->pin_values[i].value, &text, &rank) && rank < best) {
                nmf_buffer_t words = {0};
                camel(&words, text, false);
                if (words.failed)
                    n->failed = true;
                const bool usable = !words.failed && words.size;
                free(words.data);
                if (usable) {
                    value = text;
                    best = rank;
                }
            }
        }
        if (!value.size)
            return (nmf_text_t){0};
        stem(&name, op ? unnumbered(record->symbol.text) : block);
        /* Long values say enough in their first words. */
        nmf_buffer_t words = {0};
        camel(&words, value, false);
        size_t keep = words.size;
        for (size_t i = 1; keep > 32 && i < words.size; i++)
            if (i >= 24 && words.data[i] >= 'A' && words.data[i] <= 'Z')
                keep = i;
        nmf_append(&name, words.data, keep < words.size ? keep : words.size);
        name.failed = name.failed || words.failed;
        free(words.data);
    }
    nmf_text_t result = {0};
    if (name.failed)
        n->failed = true;
    else if (name.size && nmf_literal_plain_name((nmf_text_t){name.data, name.size}))
        result = nmf_arena_text(arena, name.data, name.size);
    free(name.data);
    return result;
}

/* Every record of the tree with the symbol it had before renaming. */
typedef struct before {
    nmf_ast_record_t *record;
    nmf_text_t symbol;
} before_t;

typedef struct before_list {
    before_t *items;
    size_t count, capacity;
    bool failed;
} before_list_t;

static void note_before(before_list_t *list, nmf_ast_record_t *records, size_t count)
{
    for (size_t i = 0; i < count; i++) {
        nmf_ast_record_t *record = &records[i];
        if (record->item && record->item->kind == NMF_ITEM_GRAPH)
            note_before(list, record->item->as.graph.records, record->item->as.graph.record_count);
        if (list->count == list->capacity) {
            const size_t grown = list->capacity ? 2 * list->capacity : 256;
            before_t *items = realloc(list->items, grown * sizeof(*items));
            if (!items) {
                list->failed = true;
                return;
            }
            list->items = items;
            list->capacity = grown;
        }
        list->items[list->count++] = (before_t){record, record->symbol.text};
    }
}

static bool renamed_since(const before_t *b)
{
    return !(b->record->symbol.text.size == b->symbol.size &&
             !memcmp(b->record->symbol.text.data, b->symbol.data, b->symbol.size));
}

static nmf_status_t name_nodes(nmf_ast_t *tree, naming_t *n)
{
    nmf_status_t status = nmf_ast_rename(tree, propose, n, NULL, NULL);
    if (n->failed || n->arena->failed)
        return NMF_OUT_OF_MEMORY;
    /* Names the reference check would refuse are only not given. */
    if (status == NMF_INVALID_SOURCE)
        status = NMF_OK;
    for (size_t i = 0; status == NMF_OK && i < tree->root_count; i++) {
        const nmf_ast_root_t *root = tree->roots[i];
        if (root->kind == NMF_ROOT_EXACT_SCRIPT)
            note_reads(n, root->as.script.records, root->as.script.record_count);
    }
    if (n->failed || n->arena->failed)
        return NMF_OUT_OF_MEMORY;
    if (status == NMF_OK && n->read_count) {
        status = nmf_ast_rename(tree, propose_read, n, NULL, NULL);
        if (n->failed || n->arena->failed)
            return NMF_OUT_OF_MEMORY;
        if (status == NMF_INVALID_SOURCE)
            status = NMF_OK;
    }
    return status;
}

nmf_status_t nmf_decompile_names(nmf_ast_t *tree, const nmf_ast_t *edited, nmf_buffer_t *problems)
{
    before_list_t before = {0};
    for (size_t i = 0; i < tree->root_count; i++) {
        nmf_ast_root_t *root = tree->roots[i];
        if (root->kind == NMF_ROOT_EXACT_SCRIPT)
            note_before(&before, root->as.script.records, root->as.script.record_count);
    }
    nmf_status_t status = before.failed ? NMF_OUT_OF_MEMORY : NMF_OK;
    if (status == NMF_OK && edited)
        status = nmf_ast_rename_from(tree, edited, NULL, problems);
    naming_t n = {.arena = &tree->arena};
    if (status == NMF_OK && edited) {
        n.named = malloc((before.count ? before.count : 1) * sizeof(*n.named));
        if (!n.named)
            status = NMF_OUT_OF_MEMORY;
        for (size_t i = 0; status == NMF_OK && i < before.count; i++)
            if (renamed_since(&before.items[i]))
                n.named[n.named_count++] = before.items[i].record;
        if (n.named_count)
            qsort(n.named, n.named_count, sizeof(*n.named), address_order);
    }
    if (status == NMF_OK)
        status = name_nodes(tree, &n);
    for (size_t i = 0; status == NMF_OK && i < before.count; i++) {
        nmf_ast_record_t *record = before.items[i].record;
        if (record->raw_name || !same_text(record->object.text, "node") || !renamed_since(&before.items[i]))
            continue;
        nmf_ast_value_t *saved = nmf_arena_alloc(&tree->arena, sizeof(*saved));
        if (!saved) {
            status = NMF_OUT_OF_MEMORY;
            break;
        }
        saved->kind = NMF_VALUE_STRING;
        saved->as.text = before.items[i].symbol;
        record->raw_name = saved;
    }
    free(n.reads);
    free(n.named);
    free(before.items);
    return status;
}
