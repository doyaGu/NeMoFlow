/* Presentation of detached, compiler-generated object documents. Keep
 * declaration order, saved names and literal precision independent of the
 * spelling used for references in the source. */
#include "readable.h"
#include "lexer.h"
#include "literal.h"
#include "../model/path.h"
#include <stdio.h>
#include <stdlib.h>

typedef struct {
    nmf_text_t text;
    size_t *next;
} spelling;

static const spelling *reserve(nmf_set_t *names, nmf_text_t text)
{
    const spelling *old = nmf_set_find(names, nmf_hash_text(text), &text);
    if (old)
        return old;
    spelling *s = nmf_arena_alloc(names->arena, sizeof(*s));
    if (!s)
        return NULL;
    s->text = nmf_arena_text(names->arena, text.data, text.size);
    s->next = nmf_arena_alloc(names->arena, sizeof(size_t));
    if (!s->text.data || !s->next)
        return NULL;
    *s->next = 2;
    return nmf_set_add(names, nmf_hash_text(text), s);
}

bool nmf_readable_reserve(nmf_set_t *names, nmf_text_t name)
{
    return reserve(names, name) != NULL;
}

static void reserve_local(const nmf_ast_name_t *name, void *user)
{
    if (name && name->text.size)
        reserve(user, name->text);
}

static bool reserve_item(const nmf_ast_item_t *item, void *user)
{
    reserve_local(nmf_ast_item_name(item), user);
    if (item->kind == NMF_ITEM_PORT)
        reserve_local(&item->as.port.alias, user);
    return false;
}

/* Rebuild the binding at its declaration when printing resolved data
 * edges. Work on copies: a failed lift still needs the physical records. */
static bool bind_port(nmf_arena_t *a, nmf_ast_items_t *items, const nmf_ast_item_t *arc, bool publish)
{
    const nmf_ast_expr_t *to = publish ? arc->as.connect.from : arc->as.connect.to;
    const nmf_ast_expr_t *other = publish ? arc->as.connect.to : arc->as.connect.from;
    const nmf_port_kind_t lane = publish ? NMF_PORT_OUT : NMF_PORT_IN;
    if (to->kind != NMF_EXPR_PATH || to->as.path.count > 1)
        return false;
    const nmf_ast_postfix_t *slot = to->as.path.postfix;
    bool child = to->as.path.count != 0;
    if (child && (slot->kind != NMF_POSTFIX_PORT || !nmf_text_is(slot->as.port.lane.text, publish ? "pout" : "pin")))
        return false;
    for (size_t i = 0; i < items->count; ++i) {
        const nmf_ast_item_t *owner = items->data[i];
        const nmf_ast_name_t *name = nmf_ast_item_name(owner);
        if (!name || !nmf_text_equal(name->text, to->as.path.name.text))
            continue;
        nmf_ast_item_t *copy = nmf_arena_alloc(a, sizeof(*copy));
        nmf_ast_expr_t *value = nmf_arena_alloc(a, sizeof(*value));
        if (!copy || !value)
            return false;
        *copy = *owner;
        *value = *other;
        value->mode = publish ? NMF_ARG_VALUE : NMF_ARG_FROM;
        nmf_ast_item_t *pin = copy;
        if (child && (owner->kind == NMF_ITEM_GRAPH ||
                      (owner->kind == NMF_ITEM_NODE && !owner->as.node.exact))) {
            nmf_ast_arguments_t *args = owner->kind == NMF_ITEM_GRAPH ?
                &copy->as.graph.arguments : &copy->as.node.arguments;
            nmf_ast_argument_t *all = nmf_arena_alloc(a, (args->count + 1) * sizeof(*all));
            nmf_ast_expr_t *key = nmf_arena_alloc(a, sizeof(*key));
            nmf_ast_postfix_t *index = nmf_arena_alloc(a, sizeof(*index));
            if (!all || !key || !index)
                return false;
            if (args->count)
                memcpy(all, args->items, args->count * sizeof(*all));
            *index = (nmf_ast_postfix_t){.kind = NMF_POSTFIX_INDEX, .as.index = slot->as.port.index};
            key->kind = NMF_EXPR_PATH;
            key->as.path.name = slot->as.port.lane;
            key->as.path.count = 1;
            key->as.path.postfix = index;
            if (owner->kind == NMF_ITEM_NODE)
                copy->as.node.has_arguments = true;
            value->mode = publish ? NMF_ARG_WRITES : NMF_ARG_FROM;
            all[args->count++] = (nmf_ast_argument_t){key, value};
            args->items = all;
            items->data[i] = copy;
            return true;
        }
        if (child && owner->kind == NMF_ITEM_OPERATION) {
            nmf_ast_items_t old = owner->as.operation.bindings;
            nmf_ast_item_t **ports = nmf_arena_alloc(a, (old.count + 1) * sizeof(*ports));
            pin = nmf_arena_alloc(a, sizeof(*pin));
            if (!pin || !ports)
                return false;
            if (old.count)
                memcpy(ports, old.data, old.count * sizeof(*ports));
            ports[old.count] = pin;
            copy->as.operation.bindings = (nmf_ast_items_t){ports, old.count + 1};
            *pin = (nmf_ast_item_t){.kind = NMF_ITEM_PORT, .as.port.lane = lane,
                                    .as.port.override_index = slot->as.port.index};
            value->mode = publish ? NMF_ARG_VALUE : NMF_ARG_FROM;
        } else if (child && owner->kind == NMF_ITEM_NODE && owner->as.node.exact) {
            nmf_ast_items_t body = owner->as.node.body;
            const nmf_ast_expr_t *index = slot->as.port.index;
            if (!index || index->kind != NMF_EXPR_VALUE)
                return false;
            const nmf_ast_value_t *key = index->as.value;
            size_t found = SIZE_MAX, ordinal = 0;
            for (size_t j = 0; j < body.count; ++j) {
                const nmf_ast_item_t *p = body.data[j];
                if (p->kind != NMF_ITEM_PORT || p->as.port.pulse || p->as.port.lane != lane)
                    continue;
                if ((key->kind == NMF_VALUE_UNSIGNED && key->as.unsigned_integer == ordinal) ||
                    (key->kind == NMF_VALUE_STRING && nmf_text_equal(key->as.text, p->as.port.name.text))) {
                    if (found != SIZE_MAX)
                        return false;
                    found = j;
                }
                ++ordinal;
            }
            if (found == SIZE_MAX)
                return false;
            nmf_ast_item_t **ports = nmf_arena_alloc(a, body.count * sizeof(*ports));
            pin = nmf_arena_alloc(a, sizeof(*pin));
            if (!pin || !ports)
                return false;
            memcpy(ports, body.data, body.count * sizeof(*ports));
            *pin = *ports[found];
            ports[found] = pin;
            copy->as.node.body.data = ports;
        } else if (child || pin->kind != NMF_ITEM_PORT || pin->as.port.pulse || pin->as.port.lane != lane) {
            continue;
        }
        if (publish) {
            nmf_ast_expr_t *previous = pin->as.port.destination;
            if (previous) {
                bool list = previous->kind == NMF_EXPR_LIST;
                size_t n = list ? previous->as.list.count : 1;
                nmf_ast_expr_t **sinks = nmf_arena_alloc(a, (n + 1) * sizeof(*sinks));
                nmf_ast_expr_t *all = nmf_arena_alloc(a, sizeof(*all));
                if (!sinks || !all)
                    return false;
                if (list)
                    memcpy(sinks, previous->as.list.items, n * sizeof(*sinks));
                else
                    sinks[0] = previous;
                sinks[n] = value;
                *all = (nmf_ast_expr_t){.kind = NMF_EXPR_LIST, .as.list = {sinks, n + 1}};
                value = all;
            }
            pin->as.port.destination = value;
        } else {
            if (pin->as.port.value)
                return false;
            pin->as.port.value = value;
        }
        items->data[i] = copy;
        return true;
    }
    return false;
}

bool nmf_restore_inputs(nmf_ast_items_t *items, nmf_arena_t *arena)
{
    nmf_ast_item_t **out = nmf_arena_alloc(arena, (items->count + 1) * sizeof(*out));
    if (!out)
        return false;
    size_t n = 0;
    for (size_t i = 0; i < items->count; ++i) {
        nmf_ast_item_t *v = items->data[i];
        if (v->kind != NMF_ITEM_CONNECT || v->as.connect.pulse)
            out[n++] = v;
    }
    nmf_ast_items_t body = {out, n};
    for (size_t i = 0; i < items->count; ++i) {
        nmf_ast_item_t *v = items->data[i];
        if (v->kind == NMF_ITEM_CONNECT && !v->as.connect.pulse &&
            !bind_port(arena, &body, v, false) && !bind_port(arena, &body, v, true))
            out[body.count++] = v;
    }
    *items = body;
    return !arena->failed;
}

/* A native script can have the same saved name as one of its members.
 * Pick a fresh root identifier without changing the graph or its API. */
void nmf_readable_standalone(nmf_buffer_t *out, nmf_arena_t *arena, const nmf_ast_root_t *root)
{
    nmf_set_t used = {.arena = arena, .same = nmf_set_same_text};
    nmf_ast_search_t scan = {.item = reserve_item, .local = reserve_local, .user = &used};
    nmf_ast_search_items(&scan, root->as.script.items);
    nmf_text_t key = root->name.text;
    if (nmf_set_find(&used, nmf_hash_text(key), &key)) {
        nmf_ast_root_t fresh = *root;
        fresh.name = (nmf_ast_name_t){.text = nmf_readable_name(&used, key, "", "Script")};
        if (!fresh.name.text.data) {
            out->failed = true;
            return;
        }
        nmf_printf(out, "@[name: ");
        nmf_literal_write_string(out, key);
        nmf_printf(out, "]\n");
        nmf_ast_write_root(out, &fresh);
        return;
    }
    nmf_ast_write_root(out, root);
}

static bool upper(char c) { return c >= 'A' && c <= 'Z'; }
static bool lower(char c) { return c >= 'a' && c <= 'z'; }
static bool digit(char c) { return c >= '0' && c <= '9'; }

/* Word boundaries include punctuation and the end of an acronym (UVMap).
 * Only use ASCII for identifiers. The original UTF-8 name stays in the record. */
nmf_text_t nmf_readable_name(nmf_set_t *names, nmf_text_t display, const char *prefix, const char *suffix)
{
    char base[128], candidate[160];
    size_t n = 0;
    nmf_text_t parts[] = {{prefix, strlen(prefix)}, display, {suffix, strlen(suffix)}};
    for (size_t k = 0; k < 3; k++) {
        const char *word = parts[k].data;
        size_t length = parts[k].size, start = n;
        bool boundary = true;
        for (size_t i = 0; i < length && n < (k == 2 ? 80 : 44); i++) {
            char c = word[i];
            if (!lower(c) && !upper(c) && !digit(c)) {
                boundary = true;
                continue;
            }
            if ((!n || (boundary && digit(base[n - 1]))) && digit(c))
                base[n++] = '_';
            if (upper(c)) {
                if (!n || (!boundary && i && upper(word[i - 1]) && (i + 1 == length || !lower(word[i + 1]))))
                    c += 'a' - 'A';
            } else if (lower(c) && boundary && n)
                c -= 'a' - 'A';
            base[n++] = c;
            boundary = false;
        }
        if (k == 2 && n > start && start >= n - start &&
            !memcmp(base + start, base + start - (n - start), n - start))
            n = start;
    }
    if (!n) {
        memcpy(base, "item", 4);
        n = 4;
    }
    /* Words are lower case; a reserved one reads capitalized, as its saved
     * name usually is: `True`, `On`, `Exit`. */
    if (nmf_reserved_word(base, n))
        base[0] -= 'a' - 'A';
    base[n] = 0;
    nmf_text_t key = {base, n};
    const spelling *used = nmf_set_find(names, nmf_hash_text(key), &key);
    if (used) {
        do {
            snprintf(candidate, sizeof(candidate), "%s%s%zu", base, digit(base[n - 1]) ? "_" : "",
                     (*used->next)++);
            key = (nmf_text_t){candidate, strlen(candidate)};
        } while (nmf_set_find(names, nmf_hash_text(key), &key));
    }
    const spelling *s = reserve(names, key);
    return s ? s->text : (nmf_text_t){0};
}

typedef struct {
    nmf_text_t original, alias, slot_type;
    const nmf_ast_root_t *object;
    /* In a lifted document, an object that scripts name only inside one
     * graph is declared under that graph's path; scripts use `local`. */
    nmf_text_t scope, local;
    nmf_text_t owner; /* The graph whose `local` line declares it. */
    nmf_text_t value_of; /* An implied pin's constant: the pin it feeds. */
    bool seen, output_alias;
    bool implied;
    nmf_text_t companion;
} rename_entry;

typedef struct {
    const char *source;
    bool indexed, lifted, positional, operations, calls_operation;
    nmf_set_t aliases, classes, packed, scripts, positions;
    bool units, compact;
    nmf_text_t graph_path;
    nmf_set_t *visible; /* Names scripts use, and objects they name. */
    const nmf_readable_kept_t *kept;
    nmf_buffer_t *out;
} writer;

typedef struct {
    nmf_text_t key, name, role;
} local_name;

static const local_name *position_name(writer *w, nmf_text_t path, nmf_text_t key)
{
    nmf_text_t at = nmf_ref_join(w->aliases.arena, path, key);
    return at.data ? nmf_set_find(&w->positions, nmf_hash_text(at), &at) : NULL;
}

static nmf_text_t alias(writer *w, nmf_text_t key)
{
    const rename_entry *entry = nmf_set_find(&w->aliases, nmf_hash_text(key), &key);
    return entry ? entry->alias : key;
}
static nmf_text_t script_alias(writer *w, nmf_text_t key)
{
    const rename_entry *entry = nmf_set_find(&w->aliases, nmf_hash_text(key), &key);
    return !entry ? key : entry->local.size ? entry->local : entry->alias;
}
static void write_text(nmf_buffer_t *b, nmf_text_t text) { nmf_append(b, text.data, text.size); }

/* Whether graph path `inner` is `outer` or inside it. */
static bool within(nmf_text_t inner, nmf_text_t outer)
{
    return inner.size >= outer.size && !memcmp(inner.data, outer.data, outer.size) &&
           (inner.size == outer.size || inner.data[outer.size] == '.');
}
/* A graph's parameter named at `path`: by its name inside its graph, else
 * by its graph's path from the nearest graph both are in, or from its
 * script. */
static void write_scoped(writer *w, nmf_text_t key, nmf_text_t path)
{
    const rename_entry *e = nmf_set_find(&w->aliases, nmf_hash_text(key), &key);
    if (w->units) {
        const local_name *local = e ? position_name(w, path, key) : NULL;
        if (local)
            write_text(w->out, local->name);
        else if (e || nmf_set_find(&w->scripts, nmf_hash_text(key), &key)) {
            nmf_append(w->out, "&", 1);
            nmf_literal_write_name(w->out, alias(w, key));
        } else
            write_text(w->out, key);
        return;
    }
    if (!e || !e->local.size || !e->scope.size || within(path, e->scope)) {
        write_text(w->out, script_alias(w, key));
        return;
    }
    /* n: the length of the nearest graph path both are in, by whole names. */
    size_t n = 0;
    for (size_t i = 0; i < e->scope.size;) {
        size_t j = i;
        while (j < e->scope.size && e->scope.data[j] != '.')
            j++;
        if (j > path.size || memcmp(e->scope.data + i, path.data + i, j - i) ||
            (j < path.size && path.data[j] != '.'))
            break;
        n = j + 1;
        i = j + 1;
    }
    nmf_append(w->out, e->scope.data + n, e->scope.size - n);
    nmf_append(w->out, ".", 1);
    write_text(w->out, e->local);
}

/* The longest graph path both paths lie in. */
static nmf_text_t common_scope(nmf_text_t a, nmf_text_t b)
{
    size_t n = 0;
    while (n < a.size && n < b.size && a.data[n] == b.data[n])
        n++;
    if (!(n == a.size && (n == b.size || b.data[n] == '.')) && !(n == b.size && a.data[n] == '.')) {
        while (n && a.data[n - 1] != '.')
            n--;
        n = n ? n - 1 : 0;
    }
    return (nmf_text_t){a.data, n};
}

/* The graph path at each token of a lifted script: the script's name, then
 * each `graph NAME {` inside it. Other braces do not change it. */
typedef struct {
    nmf_arena_t *arena;
    nmf_text_t path, graph; /* graph: the name after `graph`, until its brace. */
    size_t depth, nested, capacity, *closes; /* closes[k]: depth ending graph k. */
    bool after_graph, units;
} scope_tracker;

static bool track_scope(scope_tracker *t, nmf_text_t script, nmf_text_t token, int kind, int previous)
{
    if (kind == '{') {
        nmf_text_t inner = !t->depth ? script : t->graph;
        if (inner.size) {
            if (t->nested == t->capacity) {
                size_t *grown = nmf_arena_alloc(t->arena, (t->capacity = 2 * t->capacity + 8) * sizeof(size_t));
                if (!grown)
                    return false;
                if (t->nested)
                    memcpy(grown, t->closes, t->nested * sizeof(size_t));
                t->closes = grown;
            }
            t->closes[t->nested++] = t->depth;
            t->path = nmf_path_join_with(t->arena, t->path, inner, t->units ? 0 : '.');
            if (!t->path.data)
                return false;
        }
        t->depth++;
        t->graph = (nmf_text_t){0};
    } else if (kind == '}' && t->depth) {
        t->depth--;
        if (t->nested && t->closes[t->nested - 1] == t->depth)
            t->path = --t->nested ? nmf_path_parent_of(t->path, t->units ? 0 : '.') : (nmf_text_t){0};
    }
    bool word = kind == NMF_TOKEN_IDENTIFIER && previous != '.';
    if (word && t->after_graph)
        t->graph = token;
    t->after_graph = word && nmf_text_is(token, "graph");
    return true;
}

static nmf_text_t slice(const char *source, nmf_span_t span)
{
    return (nmf_text_t){source + span.begin, span.end - span.begin};
}


enum { WIDTH = 100 };

/* Object aliases can make an otherwise short assignment overflow. The
 * lexer identifies the real '=' and ';', even with quoted native names. */
static void wrap_assignment(nmf_buffer_t *out, size_t split)
{
    if (out->failed || split >= out->size || out->data[split] != ' ' ||
        memchr(out->data + split, '\n', out->size - split))
        return;
    size_t start = split;
    while (start && out->data[start - 1] != '\n')
        start--;
    if (out->size - start <= WIDTH)
        return;
    size_t indent = 4, end = out->size;
    while (start < split && out->data[start++] == ' ')
        indent++;
    nmf_printf(out, "%*s", (int)indent, "");
    if (out->failed)
        return;
    memmove(out->data + split + 1 + indent, out->data + split + 1, end - split - 1);
    out->data[split] = '\n';
    memset(out->data + split + 1, ' ', indent);
}

#include "readable_nodes.inc"

/* Only the generated script can refer to objects by bare identifier. Avoid
 * capture by script declarations, and never substitute inside a literal,
 * prototype selector, member name or imported class. */
static bool script(writer *w, const nmf_ast_root_t *r, nmf_set_t *reserve_only, nmf_arena_t *arena)
{
    nmf_text_t body = slice(w->source, r->span);
    if (w->positional && w->lifted && !reserve_only) {
        nmf_buffer_t rendered = {0};
        size_t offset = r->span.begin;
        w->graph_path = r->name.text;
        positional_items(w, &rendered, r->as.script.items, 4, &offset);
        nmf_append(&rendered, w->source + offset, r->span.end - offset);
        if (!rendered.failed)
            body = nmf_arena_text(arena, rendered.data, rendered.size);
        free(rendered.data);
        if (rendered.failed || !body.data)
            return false;
        /* A document without wires may first need O in a later script.
         * Insert its import once, before all previously rendered roots. */
        if (w->calls_operation && !w->operations) {
            static const char header[] = "import operations as O;\n\n";
            size_t previous = w->out->size;
            nmf_append(w->out, header, sizeof(header) - 1);
            if (w->out->failed)
                return false;
            memmove(w->out->data + sizeof(header) - 1, w->out->data, previous);
            memcpy(w->out->data, header, sizeof(header) - 1);
            w->operations = true;
        }
    }
    nmf_lexer_t lex;
    nmf_lexer_start(&lex, (nmf_source_t){"script", body.data, body.size});
    size_t last = 0, split = 0, call_end = 0;
    int previous = 0;
    nmf_text_t word = {0}; /* The identifier before this token, if it was one. */
    scope_tracker scope = {.arena = arena, .units = w->units};
    for (; lex.kind; nmf_lexer_next(&lex)) {
        if (w->lifted && !track_scope(&scope, r->name.text, slice(body.data, lex.span), lex.kind, previous))
            return false;
        if (lex.kind == NMF_TOKEN_IDENTIFIER && previous != '.') {
            nmf_text_t key = slice(body.data, lex.span);
            /* A node's target slot, `target Target: ...`, is no symbol's name. */
            bool slot = nmf_text_is(word, "target");
            if (reserve_only && !slot) {
                if (!reserve(reserve_only, key) || (w->visible && !reserve(w->visible, key)))
                    return false;
                rename_entry *e = (rename_entry *)nmf_set_find(&w->aliases, nmf_hash_text(key), &key);
                if (e && w->lifted) {
                    if (!w->units)
                        e->scope = e->seen ? common_scope(e->scope, scope.path) : scope.path;
                    e->seen = true;
                    /* A graph's Local, pin or output, or a node's output it
                     * names, belongs to that graph. */
                    if (nmf_text_is(word, "local") || nmf_text_is(word, "as") || nmf_text_is(word, "pin") ||
                        nmf_text_is(word, "pout"))
                        e->owner = scope.path;
                }
            } else if (!reserve_only) {
                nmf_append(w->out, body.data + last, lex.span.begin - last);
                bool owner = r->span.begin + lex.span.begin == r->as.script.owner_symbol.span.begin ||
                             (previous == '&' && r->as.script.host_identity) ||
                             (w->units && nmf_text_is(word, "script"));
                if (owner && w->units)
                    nmf_literal_write_name(w->out, alias(w, key));
                else if (owner)
                    write_text(w->out, alias(w, key));
                else if (w->lifted && !slot)
                    write_scoped(w, key, scope.path);
                else
                    write_text(w->out, key);
                last = lex.span.end;
            }
        }
        word = lex.kind == NMF_TOKEN_IDENTIFIER ? slice(body.data, lex.span) : (nmf_text_t){0};
        if (!reserve_only && w->lifted) {
            /* Split a long call before its output alias or publication,
             * once scoped names have their final lengths. */
            if (lex.kind == ')')
                call_end = w->out->size + lex.span.end - last;
            if (previous == ')' && (nmf_text_is(word, "as") || nmf_text_is(word, "writes")))
                split = call_end;
            if (lex.kind == '=')
                split = w->out->size + (lex.span.end - last);
            else if ((lex.kind == ';' || lex.kind == '{') && split) {
                nmf_append(w->out, body.data + last, lex.span.end - last);
                last = lex.span.end;
                wrap_assignment(w->out, split);
                split = 0;
            }
        }
        previous = lex.kind;
    }
    if (!reserve_only)
        nmf_append(w->out, body.data + last, body.size - last);
    return !lex.error;
}


/* Virtools supplies generic names for operation ports: "res", "Pin 0",
 * "pOut 1", "p2", "In", "Out3". A single named neighbour is a better hint
 * than the ordinal of another such object. Look exactly one hop away, so
 * cycles and forward references are harmless. */
bool nmf_readable_generic_port(nmf_text_t text)
{
    static const char *const words[] = {"", "res", "result", "pin", "pout", "in", "out", "p"};
    size_t n = text.size;
    while (n && digit(text.data[n - 1]))
        n--;
    bool numbered = n < text.size;
    while (n && text.data[n - 1] == ' ')
        n--;
    for (size_t w = 0; w < sizeof(words) / sizeof(*words); w++) {
        size_t k = strlen(words[w]);
        if (k != n || (w == 7 && !numbered) || (w == 0 && numbered))
            continue;
        size_t i = 0;
        while (i < k && (text.data[i] | 0x20) == words[w][i])
            i++;
        if (i == k)
            return true;
    }
    return false;
}

/* What the lift notes, on the lines before a declaration, for this pass:
 * `mark` then a name or a quoted text. */
static bool hint(writer *w, const nmf_ast_root_t *r, const char *mark, nmf_text_t *out)
{
    size_t end = r->span.begin, n = strlen(mark);
    for (int line = 0; line < 4; line++) {
        while (end && (w->source[end - 1] == ' ' || w->source[end - 1] == '\n'))
            end--;
        size_t begin = end;
        while (begin && w->source[begin - 1] != '\n')
            begin--;
        if (end - begin <= 3 || memcmp(w->source + begin, "// ", 3))
            return false;
        if (end - begin >= n && !memcmp(w->source + begin, mark, n)) {
            nmf_text_t text = {w->source + begin + n, end - begin - n};
            if (text.size >= 2 && text.data[0] == '"' && text.data[text.size - 1] == '"' &&
                !nmf_literal_decode_string(w->aliases.arena, text.data, text.size, &text))
                return false;
            *out = text;
            return true;
        }
        end = begin;
    }
    return false;
}
/* The parameter a lifted node shows a slot linked to, which the lift
 * notes as `// nmf name from: NAME` on the line before the slot. */
static bool link_hint(writer *w, const nmf_ast_root_t *r, nmf_text_t *out)
{
    return hint(w, r, NMF_READABLE_NAME_HINT, out);
}
/* An object's saved name: its own, or the one its prototype's slot gives,
 * which the lift notes. */
static nmf_text_t display_name(writer *w, const nmf_ast_root_t *r)
{
    const nmf_ast_value_t *name = nmf_ast_record_field(r->as.object.fields, "name");
    nmf_text_t text = {0};
    if (name && name->kind == NMF_VALUE_STRING)
        return name->as.text;
    return hint(w, r, NMF_READABLE_DISPLAY_HINT, &text) ? text : (nmf_text_t){0};
}

/* A neighbour's own name, or the name its hint gives it: one hop more. */
static nmf_text_t neighbour_name(writer *w, nmf_text_t symbol, bool follow)
{
    const rename_entry *e = nmf_set_find(&w->aliases, nmf_hash_text(symbol), &symbol);
    if (!e)
        return (nmf_text_t){0};
    nmf_text_t name = display_name(w, e->object), hinted;
    if (!nmf_readable_generic_port(name))
        return name;
    return follow && link_hint(w, e->object, &hinted) ? neighbour_name(w, hinted, false) : (nmf_text_t){0};
}

static nmf_text_t port_name(writer *w, const nmf_ast_root_t *r, nmf_text_t display)
{
    if (!nmf_readable_generic_port(display))
        return display;
    nmf_text_t hinted, name = {0};
    if (link_hint(w, r, &hinted))
        name = neighbour_name(w, hinted, false);
    else {
        const nmf_ast_value_t *f = r->as.object.fields, *ref = NULL;
        if (nmf_text_is(r->as.object.type.name.text, "ParameterIn")) {
            ref = nmf_ast_record_field(nmf_ast_record_field(f, "direct"), "source");
        } else if (nmf_text_is(r->as.object.type.name.text, "ParameterOut")) {
            const nmf_ast_value_t *to = nmf_ast_record_field(f, "destinations");
            if (to && to->kind == NMF_VALUE_ARRAY && to->as.array.count == 1)
                ref = to->as.array.items[0];
        }
        if (ref && ref->kind == NMF_VALUE_REF)
            name = neighbour_name(w, ref->as.text, true);
    }
    return name.size && !nmf_readable_generic_port(name) ? name : display;
}

/* Whether a graph, or one around it, already declares a name. Graphs are
 * named outermost first, so an inner graph's names avoid the outer ones'. */
static bool taken_in_scope(nmf_set_t *declared, nmf_arena_t *arena, nmf_text_t scope, nmf_text_t name)
{
    for (; scope.size; scope = nmf_path_parent(scope)) {
        nmf_text_t key = nmf_path_join(arena, scope, name);
        if (!key.data || nmf_set_find(declared, nmf_hash_text(key), &key))
            return true;
    }
    return false;
}
static bool scoped_name(nmf_ast_t *tree, rename_entry *e, nmf_set_t *visible, nmf_set_t *declared,
                        nmf_text_t display, const char *suffix)
{
    nmf_set_t fresh = {.arena = &tree->arena, .same = nmf_set_same_text};
    nmf_text_t base = nmf_readable_name(&fresh, display, "", suffix), name = base;
    if (!base.data)
        return false;
    nmf_buffer_t candidate = {0};
    for (size_t n = 2; nmf_set_find(visible, nmf_hash_text(name), &name) ||
                       taken_in_scope(declared, &tree->arena, e->scope, name); n++) {
        candidate.size = 0;
        nmf_printf(&candidate, "%.*s%s%zu", (int)base.size, base.data, digit(base.data[base.size - 1]) ? "_" : "",
                   n);
        if (candidate.failed) {
            free(candidate.data);
            return false;
        }
        name = (nmf_text_t){candidate.data, candidate.size};
    }
    e->local = nmf_arena_text(&tree->arena, name.data, name.size);
    free(candidate.data);
    e->alias = e->local.data ? nmf_path_join(&tree->arena, e->scope, e->local) : (nmf_text_t){0};
    return e->alias.data && reserve(declared, e->alias);
}

/* An object's name by its file ID; a packed node's pulse, which saves no
 * file ID, by its node's, its lane and its place there. */
struct nmf_kept_name {
    uint64_t id;
    uint32_t pulse; /* 0, or 1 + the lane times 65536 + the place. */
    nmf_text_t name;
};
static int compare_kept(const void *a, const void *b)
{
    const struct nmf_kept_name *x = a, *y = b;
    return x->id != y->id ? (x->id < y->id ? -1 : 1) : x->pulse < y->pulse ? -1 : x->pulse > y->pulse;
}
static uint32_t pulse_key(int output, size_t place)
{
    return place < 65536 ? 1u + (uint32_t)output * 65536u + (uint32_t)place : 0;
}
static void keep_at(nmf_readable_kept_t *k, size_t capacity, const nmf_ast_value_t *id, uint32_t pulse,
                    nmf_text_t name)
{
    if (id && id->kind == NMF_VALUE_UNSIGNED && name.size && k->count < capacity)
        k->entries[k->count++] = (struct nmf_kept_name){id->as.unsigned_integer, pulse, name};
}
static void keep(nmf_readable_kept_t *k, size_t capacity, const nmf_ast_value_t *id, nmf_text_t name)
{
    keep_at(k, capacity, id, 0, name);
}
/* The binding a lifted document gives the behavior at `path`. */
static const nmf_ast_value_t *bound_at(const nmf_ast_value_t *bindings, nmf_text_t path)
{
    for (size_t i = 0; bindings && bindings->kind == NMF_VALUE_ARRAY && i < bindings->as.array.count; i++) {
        const nmf_ast_value_t *at = nmf_ast_record_field(bindings->as.array.items[i], "instance");
        if (at && at->kind == NMF_VALUE_REF && nmf_text_equal(at->as.text, path))
            return bindings->as.array.items[i];
    }
    return NULL;
}
/* A graph's or node's pulses are its binding's, in the order declared. */
static bool keep_pulses(nmf_readable_kept_t *k, size_t capacity, nmf_arena_t *arena, const nmf_ast_value_t *bindings,
                        nmf_ast_items_t items, nmf_text_t path)
{
    const nmf_ast_value_t *binding = NULL;
    size_t next[2] = {0, 0};
    for (size_t i = 0; i < items.count; i++) {
        const nmf_ast_item_t *x = items.data[i];
        if (x->kind == NMF_ITEM_PORT && x->as.port.pulse &&
            (x->as.port.lane == NMF_PORT_IN || x->as.port.lane == NMF_PORT_OUT)) {
            int output = x->as.port.lane == NMF_PORT_OUT;
            if (!binding && !(binding = bound_at(bindings, path)))
                return true;
            const nmf_ast_value_t *ports = nmf_ast_record_field(binding, output ? "outputs" : "inputs");
            const nmf_ast_value_t *id = ports && ports->kind == NMF_VALUE_ARRAY && next[output] < ports->as.array.count
                                            ? nmf_ast_record_field(ports->as.array.items[next[output]], "id")
                                            : NULL;
            if (id)
                keep(k, capacity, id, x->as.port.name.text);
            else if (ports && ports->kind == NMF_VALUE_ARRAY && next[output] < ports->as.array.count &&
                     pulse_key(output, next[output]))
                keep_at(k, capacity, nmf_ast_record_field(binding, "id"), pulse_key(output, next[output]),
                        x->as.port.name.text);
            next[output]++;
            continue;
        }
        bool graph = x->kind == NMF_ITEM_GRAPH;
        if (!graph && x->kind != NMF_ITEM_NODE)
            continue;
        nmf_text_t inner = nmf_ref_join(arena, path, graph ? x->as.graph.name.text : x->as.node.name.text);
        if (!inner.data || !keep_pulses(k, capacity, arena, bindings, graph ? x->as.graph.items : x->as.node.body, inner))
            return false;
    }
    return true;
}
/* The local interface travels with its declaration, so no path lookup
 * is necessary when preserving names across an edit. */
static size_t keep_interface(nmf_readable_kept_t *out, size_t capacity, const nmf_ast_value_t *spec,
                             nmf_text_t name, nmf_ast_items_t items, nmf_interface_fn next_spec, void *ctx)
{
    const nmf_ast_value_t *previous = NULL;
    const nmf_ast_value_t *id = nmf_ast_record_field(spec, "id");
    if (out)
        keep(out, capacity, id, name);
    size_t count = 1, next[2] = {0};
    for (size_t i = 0; i < items.count; ++i) {
        const nmf_ast_item_t *x = items.data[i];
        if (x->kind == NMF_ITEM_PORT && x->as.port.pulse) {
            int output = x->as.port.lane == NMF_PORT_OUT;
            const nmf_ast_value_t *ports = nmf_ast_record_field(spec, output ? "outputs" : "inputs");
            size_t j = next[output]++;
            if (out && ports && ports->kind == NMF_VALUE_ARRAY && j < ports->as.array.count) {
                const nmf_ast_value_t *port = nmf_ast_record_field(ports->as.array.items[j], "id");
                if (port)
                    keep(out, capacity, port, x->as.port.name.text);
                else if (pulse_key(output, j))
                    keep_at(out, capacity, id, pulse_key(output, j), x->as.port.name.text);
            }
            ++count;
        }
        if (x->kind == NMF_ITEM_NODE || x->kind == NMF_ITEM_GRAPH) {
            previous = next_spec(ctx, x, previous);
            if (previous)
                count += keep_interface(out, capacity, previous, nmf_ast_item_name(x)->text,
                                        x->kind == NMF_ITEM_NODE ? x->as.node.body : x->as.graph.items, next_spec, ctx);
        }
    }
    return count;
}

/* A spelling hint is meaningful only at its own declaration. A single
 * parameter can also be exposed by a parent under a different name. */
static bool keep_positions(nmf_readable_kept_t *out, const nmf_ast_value_t *rows)
{
    nmf_arena_t *arena = out->positions.arena;
    for (size_t i = 0; rows && rows->kind == NMF_VALUE_ARRAY && i < rows->as.array.count; ++i) {
        const nmf_ast_value_t *row = rows->as.array.items[i];
        if (row->kind != NMF_VALUE_RECORD || row->as.record.count != 2)
            continue;
        const nmf_ast_value_t *param = nmf_ast_record_field(row, "parameter");
        const nmf_ast_field_t *field = row->as.record.fields;
        if (field->value == param)
            ++field;
        if (!param || param->kind != NMF_VALUE_REF || field->value->kind != NMF_VALUE_REF)
            continue;
        nmf_text_t path = field->value->as.text, graph = nmf_ref_parent(path);
        if (!graph.size)
            continue;
        local_name *name = nmf_arena_alloc(arena, sizeof(*name));
        if (!name)
            return false;
        name->key = nmf_ref_join(arena, graph, param->as.text);
        name->name = (nmf_text_t){path.data + graph.size + 1, path.size - graph.size - 1};
        name->role = field->key;
        if (!name->key.data || !nmf_set_add(&out->positions, nmf_hash_text(name->key), name))
            return false;
    }
    return true;
}

bool nmf_readable_keep(const nmf_ast_t *source, nmf_arena_t *arena, nmf_readable_kept_t *out,
                       nmf_interface_fn next_spec, void *ctx)
{
    size_t capacity = 0;
    *out = (nmf_readable_kept_t){.positions = {.arena = arena, .same = nmf_set_same_text}};
    for (size_t i = 0; i < source->root_count; i++) {
        const nmf_ast_root_t *r = source->roots[i];
        if (r->kind == NMF_ROOT_SCRIPT && nmf_ast_attribute(r, "persist"))
            capacity += keep_interface(NULL, 0, nmf_ast_attribute(r, "persist")->value, r->name.text,
                                       r->as.script.items, next_spec, ctx);
        if (r->kind == NMF_ROOT_OBJECT)
            capacity++;
        else if (r->kind == NMF_ROOT_DOCUMENT) {
            const nmf_ast_value_t *b = nmf_ast_record_field(r->as.object.fields, "script_bindings");
            for (size_t j = 0; b && b->kind == NMF_VALUE_ARRAY && j < b->as.array.count; j++)
                for (int output = -1; output < 2; output++) {
                    const nmf_ast_value_t *ports =
                        output < 0 ? NULL : nmf_ast_record_field(b->as.array.items[j], output ? "outputs" : "inputs");
                    capacity += output < 0 ? 1 : ports && ports->kind == NMF_VALUE_ARRAY ? ports->as.array.count : 0;
                }
        }
    }
    out->entries = capacity ? nmf_arena_alloc(arena, capacity * sizeof(*out->entries)) : NULL;
    if (capacity && !out->entries)
        return false;
    for (size_t i = 0; i < source->root_count; i++) {
        const nmf_ast_root_t *r = source->roots[i];
        const nmf_ast_value_t *f = r->as.object.fields;
        if (r->kind == NMF_ROOT_SCRIPT && nmf_ast_attribute(r, "persist"))
            keep_interface(out, capacity, nmf_ast_attribute(r, "persist")->value, r->name.text,
                           r->as.script.items, next_spec, ctx);
        if (r->kind == NMF_ROOT_OBJECT)
            keep(out, capacity, nmf_ast_record_field(f, "id"), r->name.text);
        if (r->kind != NMF_ROOT_DOCUMENT)
            continue;
        if (!keep_positions(out, nmf_ast_record_field(f, "storage")))
            return false;
        const nmf_ast_value_t *b = nmf_ast_record_field(f, "script_bindings");
        for (size_t j = 0; b && b->kind == NMF_VALUE_ARRAY && j < b->as.array.count; j++) {
            const nmf_ast_value_t *at = nmf_ast_record_field(b->as.array.items[j], "instance");
            if (at && at->kind == NMF_VALUE_REF)
                keep(out, capacity, nmf_ast_record_field(b->as.array.items[j], "id"), at->as.text);
        }
    }
    const nmf_ast_value_t *bindings = NULL;
    for (size_t i = 0; i < source->root_count && !bindings; i++)
        if (source->roots[i]->kind == NMF_ROOT_DOCUMENT)
            bindings = nmf_ast_record_field(source->roots[i]->as.object.fields, "script_bindings");
    for (size_t i = 0; bindings && i < source->root_count; i++)
        if (source->roots[i]->kind == NMF_ROOT_SCRIPT &&
            !keep_pulses(out, capacity, arena, bindings, source->roots[i]->as.script.items, source->roots[i]->name.text))
            return false;
    if (out->count)
        qsort(out->entries, out->count, sizeof(*out->entries), compare_kept);
    return true;
}
static nmf_text_t original_name(const nmf_readable_kept_t *k, const nmf_ast_value_t *id, uint32_t pulse)
{
    if (!k || !k->count || !id || id->kind != NMF_VALUE_UNSIGNED)
        return (nmf_text_t){0};
    struct nmf_kept_name key = {.id = id->as.unsigned_integer, .pulse = pulse};
    const struct nmf_kept_name *e = bsearch(&key, k->entries, k->count, sizeof(key), compare_kept);
    return e ? e->name : (nmf_text_t){0};
}
static nmf_text_t kept_at(const nmf_readable_kept_t *k, const nmf_ast_value_t *id, uint32_t pulse)
{
    nmf_text_t name = original_name(k, id, pulse);
    nmf_text_t parent = nmf_ref_parent(name);
    if (parent.size)
        name = (nmf_text_t){name.data + parent.size + 1, name.size - parent.size - 1};
    return nmf_literal_plain_name(name) ? name : (nmf_text_t){0};
}
nmf_text_t nmf_readable_kept(const nmf_readable_kept_t *k, const nmf_ast_value_t *id)
{
    return kept_at(k, id, 0);
}
nmf_text_t nmf_readable_kept_pulse(const nmf_readable_kept_t *k, const nmf_ast_value_t *node, int output,
                                   size_t place)
{
    uint32_t pulse = pulse_key(output, place);
    return pulse ? kept_at(k, node, pulse) : (nmf_text_t){0};
}

static bool names_for_objects(writer *w, nmf_ast_t *tree)
{
    nmf_set_t used = {.arena = &tree->arena, .same = nmf_set_same_text};
    rename_entry *entries = nmf_arena_alloc(&tree->arena, tree->root_count * sizeof(*entries));
    if (!entries)
        return false;
    memset(entries, 0, tree->root_count * sizeof(*entries));
    for (size_t i = 0; i < tree->root_count; i++) {
        const nmf_ast_root_t *r = tree->roots[i];
        if (r->kind == NMF_ROOT_OBJECT || r->kind == NMF_ROOT_CLASS) {
            entries[i].original = r->name.text;
            entries[i].object = r;
            nmf_set_t *index = r->kind == NMF_ROOT_OBJECT ? &w->aliases : &w->classes;
            if (!nmf_set_add(index, nmf_hash_text(r->name.text), &entries[i]))
                return false;
        }
        if (r->kind == NMF_ROOT_IMPORT && r->as.import.library && nmf_text_is(r->as.import.path, "operations") &&
            nmf_text_is(r->name.text, "O"))
            w->operations = true;
        if (r->kind == NMF_ROOT_DOCUMENT) {
            w->indexed = nmf_ast_record_field(r->as.object.fields, "format") != NULL;
            w->lifted = nmf_ast_record_field(r->as.object.fields, "script_bindings") != NULL;
        }
    }
    if (w->positional && w->lifted)
        for (size_t i = 0; i < tree->root_count; i++)
            if (tree->roots[i]->kind == NMF_ROOT_SCRIPT)
                remember_types(w, tree->roots[i]->as.script.items);
    /* Kept with the tree, so the writer never points at a finished frame. */
    w->visible = nmf_arena_alloc(&tree->arena, sizeof(nmf_set_t));
    if (!w->visible)
        return false;
    *w->visible = (nmf_set_t){.arena = &tree->arena, .same = nmf_set_same_text};
    for (size_t i = 0; i < tree->root_count; i++) {
        const nmf_ast_root_t *r = tree->roots[i];
        if (r->kind == NMF_ROOT_SCRIPT && (!reserve(&used, r->name.text) || !reserve(w->visible, r->name.text) ||
                                           !script(w, r, &used, &tree->arena)))
            return false;
        if (r->kind == NMF_ROOT_CLASS && !reserve(&used, r->name.text))
            return false;
    }
    if (w->units) {
        for (size_t i = 0; i < tree->root_count; ++i) {
            const nmf_ast_root_t *r = tree->roots[i];
            nmf_text_t ignored, input;
            if (r->kind == NMF_ROOT_SCRIPT &&
                !nmf_set_add(&w->scripts, nmf_hash_text(r->name.text), &r->name.text))
                return false;
            if (r->kind != NMF_ROOT_OBJECT)
                continue;
            entries[i].scope = (nmf_text_t){0};
            entries[i].implied = hint(w, r, NMF_READABLE_IMPLIED_HINT, &ignored);
            if (hint(w, r, NMF_READABLE_VALUE_HINT, &input)) {
                rename_entry *pin = (rename_entry *)nmf_set_find(&w->aliases, nmf_hash_text(input), &input);
                if (!pin || pin->companion.size)
                    return false;
                pin->companion = r->name.text;
            }
        }
    }
    /* A parameter a graph declares belongs to that graph; other graphs
     * name it by a path. */
    for (size_t i = 0; i < tree->root_count; i++)
        if (!w->units && entries[i].owner.size)
            entries[i].scope = entries[i].owner;
    /* Only parameters belong to a graph; other objects keep document names. */
    size_t deepest = 0;
    for (size_t i = 0; i < tree->root_count; i++) {
        const nmf_ast_root_t *r = tree->roots[i];
        nmf_text_t type = r->kind == NMF_ROOT_OBJECT ? r->as.object.type.name.text : (nmf_text_t){0};
        if (!entries[i].seen || !(type.size > 9 && !memcmp(type.data, "Parameter", 9)))
            entries[i].scope = (nmf_text_t){0};
        size_t d = nmf_path_depth(entries[i].scope);
        deepest = d > deepest ? d : deepest;
    }
    nmf_set_t declared = {.arena = &tree->arena, .same = nmf_set_same_text};
    /* Names an earlier source gave come first, as it wrote them. A graph's
     * own name is kept out of the document's too, so nothing named later in
     * the document is hidden by it inside the graph. */
    nmf_text_t pin;
    for (size_t i = 0; i < tree->root_count; i++)
        if (!w->units && tree->roots[i]->kind == NMF_ROOT_OBJECT && hint(w, tree->roots[i], NMF_READABLE_VALUE_HINT, &pin))
            entries[i].value_of = pin;
    for (size_t level = 0; w->kept && level <= deepest; level++)
    for (size_t i = 0; i < tree->root_count; i++) {
        const nmf_ast_root_t *r = tree->roots[i];
        rename_entry *e = entries + i;
        if (e->value_of.size || nmf_path_depth(e->scope) != level)
            continue;
        nmf_text_t name = r->kind == NMF_ROOT_OBJECT
                              ? nmf_readable_kept(w->kept, nmf_ast_record_field(r->as.object.fields, "id"))
                              : (nmf_text_t){0};
        if (w->units && !name.size && r->kind == NMF_ROOT_OBJECT) {
            nmf_text_t exact = original_name(w->kept, nmf_ast_record_field(r->as.object.fields, "id"), 0);
            if (exact.size && !nmf_ref_parent(exact).size)
                name = exact;
        }
        if (!name.size || (e->scope.size ? nmf_set_find(w->visible, nmf_hash_text(name), &name) ||
                                               taken_in_scope(&declared, &tree->arena, e->scope, name)
                                         : nmf_set_find(&used, nmf_hash_text(name), &name) != NULL))
            continue;
        e->local = e->scope.size ? name : (nmf_text_t){0};
        e->alias = e->scope.size ? nmf_path_join(&tree->arena, e->scope, name) : name;
        if (!e->alias.data || (e->scope.size ? !reserve(&declared, e->alias)
                                             : !reserve(&used, name) || (e->seen && !reserve(w->visible, name))))
            return false;
    }
    for (size_t i = 0; w->kept && i < tree->root_count; i++)
        if (entries[i].local.size && !reserve(&used, entries[i].local))
            return false;
    /* Objects named in the document come first, so a graph's names can
     * avoid them; then graphs' own, outermost first. */
    for (size_t level = 0; level <= deepest; level++)
    for (size_t i = 0; i < tree->root_count; i++) {
        const nmf_ast_root_t *r = tree->roots[i];
        bool scoped = entries[i].scope.size;
        if (r->kind != NMF_ROOT_OBJECT || entries[i].alias.data || entries[i].value_of.size ||
            nmf_path_depth(entries[i].scope) != level)
            continue;
        if (w->compact) {
            entries[i].alias = r->name.text;
            continue;
        }
        nmf_text_t display = port_name(w, r, display_name(w, r));
        nmf_text_t type = r->as.object.type.name.text;
        const char *suffix = "";
        if (nmf_text_equal(display, type))
            suffix = "";
        else if (!display.size)
            display = type;
        else if (nmf_text_is(type, "Texture") || nmf_text_is(type, "Material") || nmf_text_is(type, "Mesh") ||
                 nmf_text_is(type, "Scene"))
            suffix = type.data;
        else if (nmf_text_is(type, "ParameterIn"))
            suffix = "Input";
        else if (nmf_text_is(type, "ParameterOut"))
            suffix = "Output";
        if (scoped) {
            if (!scoped_name(tree, entries + i, w->visible, &declared, display, suffix))
                return false;
            continue;
        }
        entries[i].alias = nmf_readable_name(&used, display, "", suffix);
        if (!entries[i].alias.data || (entries[i].seen && !reserve(w->visible, entries[i].alias)))
            return false;
    }
    /* An implied pin's constant is named after the pin, as restoring names it. */
    for (size_t i = 0; i < tree->root_count; i++) {
        nmf_text_t of = entries[i].value_of;
        if (!of.size)
            continue;
        nmf_buffer_t b = {0};
        nmf_text_t name = alias(w, of);
        nmf_printf(&b, "%.*s#value", (int)name.size, name.data);
        entries[i].alias = b.failed ? (nmf_text_t){0} : nmf_arena_text(&tree->arena, b.data, b.size);
        free(b.data);
        entries[i].local = (nmf_text_t){0};
        if (!entries[i].alias.data)
            return false;
    }
    return true;
}

static bool hex_field(nmf_text_t key)
{
    static const char *const fields[] = {
        "flags", "moveable_flags", "mesh_flags", "member_flags", "bias_flags",
        "diffuse", "ambient", "specular", "emissive", "background", "fog_color", "color", "colors"
    };
    for (size_t i = 0; i < sizeof(fields) / sizeof(*fields); i++)
        if (nmf_text_is(key, fields[i]))
            return true;
    return false;
}

static void field_key(nmf_buffer_t *b, nmf_text_t key)
{
    if (nmf_literal_word(key))
        write_text(b, key);
    else
        nmf_literal_write_string(b, key);
    nmf_append(b, ": ", 2);
}

/* Attempt a single line, stopping at the right margin even for large meshes.
 * On failure the caller rewinds just this field, never its siblings. */
static bool flat(writer *w, const nmf_ast_value_t *v, nmf_text_t key, size_t end)
{
    nmf_buffer_t *b = w->out;
    bool record = v->kind == NMF_VALUE_RECORD;
    if (record || v->kind == NMF_VALUE_ARRAY) {
        if (nmf_text_is(key, "matrix") || nmf_text_is(key, "world_matrix"))
            return false;
        nmf_printf(b, "%s", record ? "{" : v->vector_literal ? "vec3(" : "[");
        size_t count = record ? v->as.record.count : v->as.array.count;
        for (size_t i = 0; i < count; i++) {
            if (i)
                nmf_append(b, ", ", 2);
            const nmf_ast_field_t *f = record ? &v->as.record.fields[i] : NULL;
            if (f)
                field_key(b, f->key);
            if (b->size > end ||
                !flat(w, f ? f->value : v->as.array.items[i], f ? f->key : key, end))
                return false;
        }
        nmf_append(b, record ? "}" : v->vector_literal ? ")" : "]", 1);
    } else if (v->kind == NMF_VALUE_REF) {
        bool packed = w->units && nmf_set_find(&w->packed, nmf_hash_pointer(v), v);
        if (packed)
            nmf_printf(b, "{packed: ");
        nmf_append(b, "&", 1);
        nmf_literal_write_ref(b, alias(w, v->as.text), v->port ? &v->port->name : NULL,
                              v->port && v->port->output);
        if (packed) {
            const rename_entry *e = nmf_set_find(&w->aliases, nmf_hash_text(v->as.text), &v->as.text);
            if (e->companion.size) {
                nmf_printf(b, ", constant: &");
                nmf_literal_write_name(b, alias(w, e->companion));
            }
            nmf_printf(b, "}");
        }
    } else if (w->indexed && v->kind == NMF_VALUE_UNSIGNED && v->as.unsigned_integer &&
               v->as.unsigned_integer <= UINT32_MAX && hex_field(key))
        nmf_printf(b, "0x%08X", (unsigned)v->as.unsigned_integer);
    else if (!v->span.end && v->kind == NMF_VALUE_UNSIGNED)
        nmf_printf(b, "%llu", (unsigned long long)v->as.unsigned_integer);
    else if (!v->span.end && v->kind == NMF_VALUE_NONE)
        nmf_printf(b, "none");
    else
        write_text(b, slice(w->source, v->span));
    return b->size <= end;
}

static void value(writer *w, const nmf_ast_value_t *v, nmf_text_t key, int indent, size_t line)
{
    nmf_buffer_t *b = w->out;
    size_t start = b->size;
    bool record = v->kind == NMF_VALUE_RECORD;
    if (flat(w, v, key, line + WIDTH - 1) || (!record && v->kind != NMF_VALUE_ARRAY))
        return;
    b->size = start;
    nmf_printf(b, "%s", record ? "{" : v->vector_literal ? "vec3(" : "[");
    size_t count = record ? v->as.record.count : v->as.array.count;
    bool matrix = nmf_text_is(key, "matrix") || nmf_text_is(key, "world_matrix");
    size_t row = matrix ? (count == 12 ? 3 : 4) : 1;
    if (!matrix && (nmf_text_is(key, "positions") || nmf_text_is(key, "normals")))
        row = 3;
    else if (nmf_text_is(key, "uv"))
        row = 2;
    for (size_t i = 0; i < count;) {
        if (i)
            nmf_append(b, ",", 1);
        /* Keep a whole point or UV pair together when packing a row. */
        size_t stop = i + row < count ? i + row : count;
        if (!record && i && !matrix) {
            size_t mark = b->size;
            nmf_append(b, " ", 1);
            size_t j = i;
            for (; j < stop; j++) {
                if (j != i)
                    nmf_append(b, ", ", 2);
                if (!flat(w, v->as.array.items[j], key, line + WIDTH - 1))
                    break;
            }
            if (j == stop) {
                i = stop;
                continue;
            }
            b->size = mark;
        }
        line = b->size + 1;
        nmf_printf(b, "\n%*s", indent + 4, "");
        if (record) {
            const nmf_ast_field_t *f = &v->as.record.fields[i++];
            field_key(b, f->key);
            value(w, f->value, f->key, indent + 4, line);
        } else {
            for (size_t j = i; j < stop; j++) {
                if (j != i)
                    nmf_append(b, ", ", 2);
                value(w, v->as.array.items[j], key, indent + 4, line);
            }
            i = stop;
        }
    }
    nmf_printf(b, "\n%*s%s", indent, "", record ? "}" : v->vector_literal ? ")" : "]");
}

void nmf_readable_value(nmf_buffer_t *out, const char *source, const nmf_ast_value_t *v, int indent, bool inline_value)
{
    writer w = {.source = source, .out = out, .indexed = true};
    size_t line = out->size;
    while (line && out->data[line-1] != '\n')
        --line;
    size_t mark = out->size;
    if (inline_value && flat(&w, v, (nmf_text_t){0}, line + 144))
        return;
    out->size = mark;
    value(&w, v, (nmf_text_t){0}, indent, line);
}

#include "readable_slots.inc"

/* The indexed editing view keeps ordinal names and the original field
 * layout. Insert only the explicit supplies at their actual AST positions,
 * never by matching the spelling of a parameter elsewhere in the table. */
static bool compact_supplies(writer *w, const nmf_ast_value_t *v, size_t *cursor)
{
    if (v->kind == NMF_VALUE_ARRAY) {
        for (size_t i = 0; i < v->as.array.count; ++i)
            if (!compact_supplies(w, v->as.array.items[i], cursor))
                return false;
    } else if (v->kind == NMF_VALUE_RECORD) {
        for (size_t i = 0; i < v->as.record.count; ++i)
            if (!compact_supplies(w, v->as.record.fields[i].value, cursor))
                return false;
    } else if (v->kind == NMF_VALUE_REF && nmf_set_find(&w->packed, nmf_hash_pointer(v), v)) {
        if (v->span.begin < *cursor)
            return false;
        nmf_append(w->out, w->source + *cursor, v->span.begin - *cursor);
        if (!flat(w, v, (nmf_text_t){0}, SIZE_MAX))
            return false;
        *cursor = v->span.end;
    }
    return true;
}

bool nmf_readable_document(nmf_ast_t *tree, nmf_buffer_t *out, const nmf_readable_kept_t *kept,
                           bool positional, bool compact)
{
    writer w = {.source = tree->source.text,
                .units = tree->linked_document,
                .compact = compact,
                .packed = {.arena = &tree->arena, .same = nmf_set_same_pointer},
                .positions = {.arena = &tree->arena, .same = nmf_set_same_text},
                .scripts = {.arena = &tree->arena, .same = nmf_set_same_text},
                .out = out,
                .kept = kept,
                .positional = positional,
                .aliases = {.arena = &tree->arena, .same = nmf_set_same_text},
                .classes = {.arena = &tree->arena, .same = nmf_set_same_text}};
    if (!names_for_objects(&w, tree) || (w.units && !project_slots(&w, tree, false)))
        return false;
    for (size_t i = 0; i < tree->root_count; i++) {
        const nmf_ast_root_t *r = tree->roots[i];
        nmf_text_t implied;
        /* A packed node's binding names it, and restoring declares it. */
        if (r->kind == NMF_ROOT_OBJECT && hint(&w, r, NMF_READABLE_IMPLIED_HINT, &implied))
            continue;
        if (out->size)
            nmf_append(out, "\n", 1);
        if (r->kind == NMF_ROOT_SCRIPT) {
            if (!script(&w, r, NULL, &tree->arena))
                return false;
        } else if (r->kind == NMF_ROOT_OBJECT || r->kind == NMF_ROOT_DOCUMENT) {
            const nmf_ast_value_t *fields = r->as.object.fields;
            size_t head = r->span.begin;
            const nmf_ast_value_t *schema = NULL;
            if (r->kind == NMF_ROOT_OBJECT) {
                nmf_text_t type = r->as.object.type.name.text;
                const rename_entry *cls = nmf_set_find(&w.classes, nmf_hash_text(type), &type);
                if (cls && nmf_ast_attribute(cls->object, "section"))
                    schema = cls->object->as.object.fields;
                nmf_append(out, w.source + head, r->name.span.begin - head);
                nmf_literal_write_name(out, alias(&w, r->name.text));
                head = r->name.span.end;
            } else if (w.lifted)
                nmf_printf(out, "// Document settings\n");
            nmf_append(out, w.source + head, fields->span.begin + 1 - head);
            if (w.units && w.lifted && r->kind == NMF_ROOT_DOCUMENT && !project_slots(&w, tree, true))
                return false;
            if (compact) {
                size_t cursor = fields->span.begin + 1;
                if (!compact_supplies(&w, fields, &cursor) || cursor > r->span.end)
                    return false;
                nmf_append(out, w.source + cursor, r->span.end - cursor);
                nmf_append(out, "\n", 1);
                continue;
            }
            /* A short object reads on one line: `object x: T { a: 1; b: 2; }`. */
            if (r->kind == NMF_ROOT_OBJECT && fields->as.record.count) {
                size_t mark = out->size, line = mark;
                while (line && out->data[line - 1] != '\n')
                    line--;
                bool fits = true;
                for (size_t j = 0; fits && j < fields->as.record.count; j++) {
                    const nmf_ast_field_t *f = &fields->as.record.fields[j];
                    nmf_append(out, " ", 1);
                    field_key(out, f->key);
                    fits = flat(&w, f->value, f->key, line + WIDTH);
                    nmf_append(out, ";", 1);
                }
                nmf_append(out, " }", 2);
                if (fits && out->size <= line + WIDTH && !out->failed) {
                    nmf_append(out, "\n", 1);
                    continue;
                }
                out->size = mark;
            }
            for (size_t j = 0; j < fields->as.record.count; j++) {
                const nmf_ast_field_t *f = &fields->as.record.fields[j];
                size_t line = out->size + 1;
                nmf_append(out, "\n    ", 5);
                field_key(out, f->key);
                const nmf_ast_value_t *spec = nmf_ast_record_field(schema, f->key.data);
                nmf_text_t layout = spec && spec->kind == NMF_VALUE_TYPE &&
                                            nmf_text_is(spec->as.type.name.text, "matrix")
                                        ? spec->as.type.name.text : f->key;
                value(&w, f->value, layout, 4, line);
                nmf_append(out, ";", 1);
            }
            nmf_append(out, "\n}", 2);
        } else
            write_text(out, slice(w.source, r->span));
        nmf_append(out, "\n", 1);
    }
    return !out->failed && !tree->arena.failed;
}
