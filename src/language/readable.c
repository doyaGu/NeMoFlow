/* Presentation of detached, compiler-generated object documents. Keep
 * declaration order, saved names and literal precision independent of the
 * spelling used for references in the source. */
#include "readable.h"
#include "lexer.h"
#include "literal.h"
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
    if (nmf_reserved_word(base, n))
        base[n++] = '_';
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
    nmf_text_t original, alias;
    const nmf_ast_root_t *object;
    /* In a lifted document, an object that scripts name only inside one
     * graph is declared under that graph's path; scripts use `local`. */
    nmf_text_t scope, local;
    bool seen;
} rename_entry;

typedef struct {
    const char *source;
    bool indexed, lifted;
    nmf_set_t aliases, classes;
    nmf_set_t *visible; /* Names scripts use, and objects they name. */
    nmf_buffer_t *out;
} writer;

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
static nmf_text_t join_scope(nmf_arena_t *arena, nmf_text_t outer, nmf_text_t inner)
{
    if (!outer.size)
        return nmf_arena_text(arena, inner.data, inner.size);
    char *t = nmf_arena_alloc(arena, outer.size + inner.size + 2);
    if (!t)
        return (nmf_text_t){0};
    memcpy(t, outer.data, outer.size);
    t[outer.size] = '.';
    memcpy(t + outer.size + 1, inner.data, inner.size);
    t[outer.size + 1 + inner.size] = 0;
    return (nmf_text_t){t, outer.size + 1 + inner.size};
}
static nmf_text_t parent_scope(nmf_text_t s)
{
    size_t n = s.size;
    while (n && s.data[n - 1] != '.')
        n--;
    return (nmf_text_t){s.data, n ? n - 1 : 0};
}

static nmf_text_t slice(const char *source, nmf_span_t span)
{
    return (nmf_text_t){source + span.begin, span.end - span.begin};
}

static void write_text(nmf_buffer_t *b, nmf_text_t text) { nmf_append(b, text.data, text.size); }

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

/* Only the generated script can refer to objects by bare identifier. Avoid
 * capture by script declarations, and never substitute inside a literal,
 * prototype selector, member name or imported class. */
static bool script(writer *w, const nmf_ast_root_t *r, nmf_set_t *reserve_only, nmf_arena_t *arena)
{
    nmf_text_t body = slice(w->source, r->span);
    nmf_lexer_t lex;
    nmf_lexer_start(&lex, (nmf_source_t){"script", body.data, body.size});
    size_t last = 0, split = 0;
    int previous = 0;
    /* The graph path at each token: the script, then each `graph NAME {`.
     * scopes[k] is the brace depth that closes the k-th nested graph. */
    nmf_text_t scope = {0}, graph = {0};
    size_t depth = 0, nested = 0, capacity = 0, *scopes = NULL;
    bool after_graph = false;
    for (; lex.kind; nmf_lexer_next(&lex)) {
        if (reserve_only && w->lifted) {
            if (lex.kind == '{') {
                nmf_text_t inner = !depth ? r->name.text : graph;
                if (inner.size) {
                    if (nested == capacity) {
                        size_t *grown = nmf_arena_alloc(arena, (capacity = 2 * capacity + 8) * sizeof(size_t));
                        if (!grown)
                            return false;
                        if (nested)
                            memcpy(grown, scopes, nested * sizeof(size_t));
                        scopes = grown;
                    }
                    scopes[nested++] = depth;
                    scope = join_scope(arena, scope, inner);
                    if (!scope.data)
                        return false;
                }
                depth++;
                graph = (nmf_text_t){0};
            } else if (lex.kind == '}' && depth) {
                depth--;
                if (nested && scopes[nested - 1] == depth) {
                    nested--;
                    scope = nested ? parent_scope(scope) : (nmf_text_t){0};
                }
            }
            if (lex.kind == NMF_TOKEN_IDENTIFIER && after_graph)
                graph = slice(body.data, lex.span);
            after_graph = lex.kind == NMF_TOKEN_IDENTIFIER && previous != '.' &&
                          nmf_text_is(slice(body.data, lex.span), "graph");
        }
        if (lex.kind == NMF_TOKEN_IDENTIFIER && previous != '.') {
            nmf_text_t key = slice(body.data, lex.span);
            if (reserve_only) {
                if (!reserve(reserve_only, key) || (w->visible && !reserve(w->visible, key)))
                    return false;
                rename_entry *e = (rename_entry *)nmf_set_find(&w->aliases, nmf_hash_text(key), &key);
                if (e && w->lifted) {
                    e->scope = e->seen ? common_scope(e->scope, scope) : scope;
                    e->seen = true;
                }
            } else {
                nmf_append(w->out, body.data + last, lex.span.begin - last);
                bool owner = r->span.begin + lex.span.begin == r->as.script.owner_symbol.span.begin;
                write_text(w->out, owner ? alias(w, key) : w->lifted ? script_alias(w, key) : key);
                last = lex.span.end;
            }
        }
        if (!reserve_only && w->lifted) {
            if (lex.kind == '=')
                split = w->out->size + (lex.span.end - last);
            else if (lex.kind == ';' && split) {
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

static nmf_text_t display_name(const nmf_ast_root_t *r)
{
    const nmf_ast_value_t *name = nmf_ast_record_field(r->as.object.fields, "name");
    return name && name->kind == NMF_VALUE_STRING ? name->as.text : (nmf_text_t){0};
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

/* The parameter a lifted node shows a slot linked to, which the lift
 * notes as `// nmf name from: NAME` on the line before the slot. */
static bool link_hint(writer *w, const nmf_ast_root_t *r, nmf_text_t *out)
{
    static const char mark[] = "// nmf name from: ";
    size_t end = r->span.begin;
    while (end && (w->source[end - 1] == ' ' || w->source[end - 1] == '\n'))
        end--;
    size_t begin = end;
    while (begin && w->source[begin - 1] != '\n')
        begin--;
    size_t n = sizeof(mark) - 1;
    if (end - begin <= n || memcmp(w->source + begin, mark, n))
        return false;
    nmf_text_t name = {w->source + begin + n, end - begin - n};
    if (name.size >= 2 && name.data[0] == '"' && name.data[name.size - 1] == '"') {
        name.data++;
        name.size -= 2;
    }
    *out = name;
    return true;
}

/* A neighbour's own name, or the name its hint gives it: one hop more. */
static nmf_text_t neighbour_name(writer *w, nmf_text_t symbol, bool follow)
{
    const rename_entry *e = nmf_set_find(&w->aliases, nmf_hash_text(symbol), &symbol);
    if (!e)
        return (nmf_text_t){0};
    nmf_text_t name = display_name(e->object), hinted;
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
    for (; scope.size; scope = parent_scope(scope)) {
        nmf_text_t key = join_scope(arena, scope, name);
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
    e->alias = e->local.data ? join_scope(&tree->arena, e->scope, e->local) : (nmf_text_t){0};
    return e->alias.data && reserve(declared, e->alias);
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
        if (r->kind == NMF_ROOT_DOCUMENT) {
            w->indexed = nmf_ast_record_field(r->as.object.fields, "format") != NULL;
            w->lifted = nmf_ast_record_field(r->as.object.fields, "script_bindings") != NULL;
        }
    }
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
    /* Only parameters belong to a graph; other objects keep document names. */
    for (size_t i = 0; i < tree->root_count; i++) {
        const nmf_ast_root_t *r = tree->roots[i];
        if (r->kind == NMF_ROOT_OBJECT && entries[i].seen && entries[i].scope.size &&
            !(r->as.object.type.name.text.size > 9 && !memcmp(r->as.object.type.name.text.data, "Parameter", 9)))
            entries[i].scope = (nmf_text_t){0};
    }
    /* Objects named in the document come first, so a graph's names can
     * avoid them; then graphs' own, outermost first. */
    nmf_set_t declared = {.arena = &tree->arena, .same = nmf_set_same_text};
    size_t deepest = 0;
    for (size_t i = 0; i < tree->root_count; i++)
        if (entries[i].seen && entries[i].scope.size) {
            size_t d = 1;
            for (size_t k = 0; k < entries[i].scope.size; k++)
                d += entries[i].scope.data[k] == '.';
            deepest = d > deepest ? d : deepest;
        }
    for (size_t level = 0; level <= deepest; level++)
    for (size_t i = 0; i < tree->root_count; i++) {
        const nmf_ast_root_t *r = tree->roots[i];
        bool scoped = entries[i].seen && entries[i].scope.size;
        size_t d = 0;
        if (scoped) {
            d = 1;
            for (size_t k = 0; k < entries[i].scope.size; k++)
                d += entries[i].scope.data[k] == '.';
        }
        if (r->kind != NMF_ROOT_OBJECT || d != level)
            continue;
        nmf_text_t display = port_name(w, r, display_name(r));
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
        nmf_append(b, "&", 1);
        nmf_literal_write_name(b, alias(w, v->as.text));
    } else if (w->indexed && v->kind == NMF_VALUE_UNSIGNED && v->as.unsigned_integer &&
               v->as.unsigned_integer <= UINT32_MAX && hex_field(key))
        nmf_printf(b, "0x%08X", (unsigned)v->as.unsigned_integer);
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

bool nmf_readable_document(nmf_ast_t *tree, nmf_buffer_t *out)
{
    writer w = {.source = tree->source.text,
                .out = out,
                .aliases = {.arena = &tree->arena, .same = nmf_set_same_text},
                .classes = {.arena = &tree->arena, .same = nmf_set_same_text}};
    if (!names_for_objects(&w, tree))
        return false;
    for (size_t i = 0; i < tree->root_count; i++) {
        const nmf_ast_root_t *r = tree->roots[i];
        if (i)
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
            } else
                nmf_printf(out, "// Document settings and native bindings\n");
            nmf_append(out, w.source + head, fields->span.begin + 1 - head);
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
