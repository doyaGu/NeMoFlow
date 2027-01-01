/* Recursive-descent parser from source text to the syntax tree in ast.h.
 * Parsing stops at the first error; the tree is returned only when the whole
 * source is accepted. */
#include "ast.h"
#include "lexer.h"
#include "trivia.h"
#include "literal.h"
#include "selector.h"

#include "../model/ascii.h"
#include "../model/number.h"
#include "../model/angle.h"
#include "../model/set.h"
#include <errno.h>
#include <float.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>


enum {
    VALUE_DEPTH = 256,     /* Nested arrays and records. */
    EXPRESSION_DEPTH = 64,
    BLOCK_DEPTH = NMF_GRAPH_DEPTH_MAX /* Nested statements, and nested graph bodies. */
};

typedef struct parser {
    nmf_ast_t *tree;
    const nmf_source_t *source; /* Stable source identity for AST spans. */
    nmf_lexer_t lex;
    nmf_arena_t *arena;
    nmf_diagnostics_t *diagnostics;
    size_t previous_end; /* End of the last consumed token. */
    unsigned field_depth;
    bool extensions;
    bool persistent; /* Hosted script with a saved interface. */
    bool action;
    bool action_call;
    bool receiver, emitter;
    unsigned cell_depth;
    bool identified; /* Hosted script with declaration-local object IDs. */
    bool hosted; /* Inside a script for a named document object. */
    nmf_resource_t **resource_tail;
    unsigned bundle_arg_depth;
    bool flat, node_slots;
    bool external; /* In an extern block's body. */
    bool failed;
} parser_t;

/* ---- Errors and tokens ------------------------------------------------- */

/* Only the first error is recorded: later ones are usually its consequences. */
static void report(parser_t *p, nmf_diagnostic_code_t code, nmf_span_t span, const char *format,
                   va_list args)
{
    if (p->failed)
        return;
    p->failed = true;
    nmf_diagnostics_vadd(p->diagnostics, code, NULL, span, format, args);
}
static void fail_at(parser_t *p, nmf_span_t span, const char *format, ...)
{
    va_list args;
    va_start(args, format);
    report(p, NMF_DIAGNOSTIC_SYNTAX, span, format, args);
    va_end(args);
}
static void fail(parser_t *p, const char *format, ...)
{
    va_list args;
    va_start(args, format);
    report(p, NMF_DIAGNOSTIC_SYNTAX, p->lex.span, format, args);
    va_end(args);
}
static void out_of_memory(parser_t *p)
{
    if (!p->failed)
        nmf_diagnostics_add(p->diagnostics, NMF_DIAGNOSTIC_MEMORY, NULL, p->lex.span, "Out of memory");
    p->failed = true;
}
static void *allocate(parser_t *p, size_t size)
{
    void *memory = nmf_arena_alloc(p->arena, size);
    if (!memory)
        out_of_memory(p);
    return memory;
}

/* The whole token as it appears in a message. Escape non-printable bytes
 * without assuming the source uses the host locale's encoding. */
static const char *describe_token(const parser_t *p, nmf_buffer_t *out)
{
    if (p->lex.kind == NMF_TOKEN_END)
        return "the end of the source";
    const char *s = p->lex.source.text + p->lex.span.begin;
    size_t size = p->lex.span.end - p->lex.span.begin;
    if (size == 1 && ((unsigned char)*s < 32 || (unsigned char)*s > 126))
        nmf_printf(out, "byte 0x%02X", (unsigned char)*s);
    else {
        static const char hex[] = "0123456789ABCDEF";
        nmf_append(out, "'", 1);
        for (size_t i = 0; i < size && !out->failed; i++) {
            unsigned char c = (unsigned char)s[i];
            if (c >= 32 && c <= 126)
                nmf_append(out, s + i, 1);
            else {
                const char escaped[] = {'\\', 'x', hex[c >> 4], hex[c & 15]};
                nmf_append(out, escaped, sizeof(escaped));
            }
        }
        nmf_append(out, "'", 1);
    }
    return out->failed ? "the current token" : out->data;
}

/* Format the found token last, optionally after the expected word. */
static void token_error(parser_t *p, nmf_diagnostic_code_t code, const char *format,
                        const char *expected)
{
    if (p->failed)
        return;
    p->failed = true;
    nmf_buffer_t token = {0};
    const char *found = p->diagnostics->quiet ? "" : describe_token(p, &token);
    if (expected)
        nmf_diagnostics_add(p->diagnostics, code, NULL, p->lex.span, format, expected, found);
    else
        nmf_diagnostics_add(p->diagnostics, code, NULL, p->lex.span, format, found);
    nmf_free(token.data);
}

static void fail_found(parser_t *p, const char *format)
{
    token_error(p, NMF_DIAGNOSTIC_SYNTAX, format, NULL);
}

static void expected_word(parser_t *p, const char *word)
{
    token_error(p, NMF_DIAGNOSTIC_SYNTAX, "Expected '%s' but found %s", word);
}
static void advance(parser_t *p)
{
    p->previous_end = p->lex.span.end;
    nmf_lexer_next(&p->lex);
    if (p->lex.error)
        fail(p, p->lex.error);
}
static bool take(parser_t *p, int kind)
{
    if (!p->failed && p->lex.kind == kind) {
        advance(p);
        return true;
    }
    return false;
}
static bool need(parser_t *p, int kind)
{
    if (take(p, kind))
        return true;
    if (kind == NMF_TOKEN_RANGE || kind == NMF_TOKEN_RANGE_INCLUSIVE)
        expected_word(p, kind == NMF_TOKEN_RANGE ? ".." : "..=");
    else {
        const char punctuation[] = {(char)kind, 0};
        expected_word(p, punctuation);
    }
    return false;
}
static bool at_word(const parser_t *p, const char *word)
{
    return nmf_lexer_is(&p->lex, word);
}
static bool word(parser_t *p, const char *text)
{
    if (!at_word(p, text))
        return false;
    advance(p);
    return true;
}
static bool need_word(parser_t *p, const char *text)
{
    if (word(p, text))
        return true;
    expected_word(p, text);
    return false;
}
static const char *token_text(const parser_t *p)
{
    return p->lex.source.text + p->lex.span.begin;
}
static size_t token_size(const parser_t *p)
{
    return p->lex.span.end - p->lex.span.begin;
}
static nmf_span_t span_from(const parser_t *p, size_t begin)
{
    return (nmf_span_t){begin, p->previous_end > begin ? p->previous_end : begin};
}

/* Arena-backed growable array: `vec` is any struct with items, count and
 * capacity members. Nothing is appended once memory runs out. */
static void *reserve(parser_t *p, void *items, size_t count, size_t *capacity, size_t size)
{
    if (count < *capacity)
        return items;
    size_t next = *capacity ? *capacity * 2 : 4;
    void *copy = next > SIZE_MAX / size ? NULL : allocate(p, next * size);
    if (!copy)
        return NULL;
    if (count)
        memcpy(copy, items, count * size);
    *capacity = next;
    return copy;
}
#define PUSH(p, vec, value)                                                                \
    do {                                                                                   \
        void *grown_ = reserve((p), (vec).items, (vec).count, &(vec).capacity,             \
                               sizeof(*(vec).items));                                      \
        if (grown_) {                                                                      \
            (vec).items = grown_;                                                          \
            (vec).items[(vec).count++] = (value);                                          \
        }                                                                                  \
    } while (0)

/* ---- Names and scalars ------------------------------------------------- */

bool nmf_reserved_word(const char *text, size_t size)
{
    static const char *const reserved[] = {
        "script",    "overlay",  "on",       "extern",  "object", "parameter", "column",
        "in",        "out",      "pin",      "pout",    "const",  "reg",       "local",
        "setting",   "target",   "pulse",    "wire",    "graph",  "node",      "operation",
        "raw",       "io",       "behavior", "link",    "expose", "as",
        "ref",       "delete",   "region",   "replace", "with",   "lifecycle", "generate",
        "for",       "let",      "update",   "if",      "else",   "case",     "match",
        "default",   "call",     "emit",     "after",   "cancel", "goto",      "return",
        "fsm",       "state",    "enter",    "exit",    "true",   "false",     "none",
        "self",      "_"};
    for (size_t i = 0; i < sizeof(reserved) / sizeof(*reserved); i++)
        if (strlen(reserved[i]) == size && !memcmp(text, reserved[i], size))
            return true;
    return false;
}

/* The current identifier token as a name, whatever word it is. */
static nmf_ast_name_t word_name(parser_t *p)
{
    nmf_ast_name_t name = {.span = p->lex.span};
    name.text = nmf_arena_text(p->arena, token_text(p), token_size(p));
    if (!name.text.data)
        out_of_memory(p);
    advance(p);
    return name;
}
static bool identifier(parser_t *p, nmf_ast_name_t *out)
{
    if (p->failed)
        return false;
    if (p->lex.kind != NMF_TOKEN_IDENTIFIER) {
        fail_found(p, "Expected a name but found %s");
        return false;
    }
    if (nmf_reserved_word(token_text(p), token_size(p))) {
        fail_found(p, "%s is a reserved word and cannot name a declaration");
        return false;
    }
    *out = word_name(p);
    return out->text.data != NULL;
}
static bool string(parser_t *p, nmf_ast_name_t *out)
{
    if (p->failed)
        return false;
    if (p->lex.kind != NMF_TOKEN_STRING) {
        fail_found(p, "Expected a quoted string but found %s");
        return false;
    }
    nmf_ast_name_t name = {.quoted = true, .span = p->lex.span};
    bool ok = nmf_literal_decode_string(p->arena, token_text(p), token_size(p), &name.text);
    if (!ok)
        fail(p, "Invalid string escape or encoding");
    advance(p);
    if (ok)
        *out = name;
    return ok;
}
static bool has_nul(nmf_text_t text)
{
    return text.size && memchr(text.data, 0, text.size);
}
/* A declared name: an identifier, or a non-empty quoted name. */
static bool structural_name(parser_t *p, nmf_ast_name_t *out)
{
    bool ok = p->lex.kind == NMF_TOKEN_STRING ? string(p, out) : identifier(p, out);
    if (!ok)
        return false;
    if (!out->text.size || has_nul(out->text)) {
        fail_at(p, out->span, "A name cannot be empty or contain NUL");
        return false;
    }
    return true;
}
/* A member of a type's body. One of an enum or flags type is named as the
 * original names it, which can be the empty name, written "". */
static bool member_name(parser_t *p, nmf_type_body_t body, nmf_ast_name_t *out)
{
    if (body == NMF_TYPE_BODY_STRUCT || p->lex.kind != NMF_TOKEN_STRING)
        return structural_name(p, out);
    if (!string(p, out))
        return false;
    if (has_nul(out->text)) {
        fail_at(p, out->span, "A name cannot contain NUL");
        return false;
    }
    return true;
}
static bool binding_name(parser_t *p, nmf_ast_name_t *out)
{
    if (at_word(p, "_")) {
        *out = word_name(p);
        return out->text.data != NULL;
    }
    return identifier(p, out);
}

static bool magnitude(parser_t *p, uint64_t *out, bool wide)
{
    if (p->lex.kind != NMF_TOKEN_INTEGER) {
        fail_found(p, "Expected an integer but found %s");
        return false;
    }
    const char *s = token_text(p);
    size_t size = token_size(p), i = 0;
    unsigned base = 10;
    if (size >= 2 && s[0] == '0' && s[1] == 'x') {
        i = 2;
        base = 16;
    }
    if (i == size) {
        fail(p, "A hexadecimal integer needs digits");
        return false;
    }
    uint64_t n = 0;
    const uint64_t limit = wide ? UINT64_MAX : UINT32_MAX;
    for (; i < size; i++) {
        unsigned digit = nmf_ascii_digit(s[i]) ? (unsigned)(s[i] - '0')
                                                : (unsigned)(nmf_ascii_lower(s[i]) - 'a') + 10;
        if (n > (limit - digit) / base) {
            fail(p, wide ? "Integer magnitude exceeds uint64" : "Integer does not fit a 32-bit field");
            return false;
        }
        n = n * base + digit;
    }
    *out = n;
    advance(p);
    return true;
}

static bool integer(parser_t *p, uint64_t *out)
{
    return magnitude(p, out, false);
}

static nmf_ast_value_t *new_value(parser_t *p, nmf_value_kind_t kind, size_t begin)
{
    nmf_ast_value_t *v = allocate(p, sizeof(*v));
    if (v) {
        v->kind = kind;
        v->span = span_from(p, begin);
    }
    return v;
}
static nmf_ast_value_t *integer_value(parser_t *p, bool negative, size_t begin, bool wide)
{
    nmf_span_t digits = p->lex.span;
    uint64_t n;
    if (!magnitude(p, &n, wide))
        return NULL;
    if (wide && n > (negative ? 2147483648ULL : UINT32_MAX)) {
        nmf_ast_value_t *v = new_value(p, NMF_VALUE_WIDE, begin);
        if (v) {
            v->as.unsigned_integer = n;
            v->negative_magnitude = negative;
        }
        return v;
    }
    if (negative && n > 2147483648ULL) {
        fail_at(p, digits, "Integer does not fit a 32-bit field");
        return NULL;
    }
    /* Zero has no sign. */
    nmf_ast_value_t *v = new_value(p, negative && n ? NMF_VALUE_SIGNED : NMF_VALUE_UNSIGNED, begin);
    if (v && v->kind == NMF_VALUE_SIGNED)
        v->as.signed_integer = -(int64_t)n;
    else if (v)
        v->as.unsigned_integer = n;
    return v;
}
/* The current number token as NUL-terminated text for strtod. */
static const char *number_text(parser_t *p)
{
    nmf_text_t text = nmf_arena_text(p->arena, token_text(p), token_size(p));
    if (!text.data)
        out_of_memory(p);
    return text.data;
}

/* ---- Literal values ---------------------------------------------------- */

static nmf_ast_value_t *value(parser_t *p, unsigned depth);

static nmf_ast_value_t *signed_number(parser_t *p)
{
    size_t begin = p->lex.span.begin;
    bool negative = take(p, '-');
    if (p->lex.kind == NMF_TOKEN_TIME) {
        const char *text = number_text(p);
        if (!text)
            return NULL;
        char *end = NULL;
        errno = 0;
        double amount = nmf_strtod_c(text, &end);
        bool valid = !errno && end != text && (!strcmp(end, "ms") || !strcmp(end, "s"));
        double ms = valid && *end == 's' ? amount * 1000.0 : amount;
        if (!valid || !isfinite(ms) || ms > FLT_MAX || (ms != 0.0 && (float)ms == 0.0f)) {
            fail(p, "Time literal must fit finite binary32 milliseconds");
            return NULL;
        }
        advance(p);
        nmf_ast_value_t *v = new_value(p, NMF_VALUE_TIME, begin);
        if (v)
            v->as.real = negative ? -ms : ms;
        return v;
    }
    if (p->lex.kind == NMF_TOKEN_ANGLE) {
        const char *text = number_text(p);
        if (!text)
            return NULL;
        char *end = NULL;
        errno = 0;
        double degrees = nmf_strtod_c(text, &end);
        float radians = nmf_angle_radians(degrees);
        if (errno || end == text || strcmp(end, "deg") || !isfinite(radians) ||
            (degrees != 0.0 && radians == 0.0f)) {
            fail(p, "Angle literal must fit finite binary32 radians");
            return NULL;
        }
        advance(p);
        nmf_ast_value_t *v = new_value(p, NMF_VALUE_ANGLE, begin);
        if (v)
            v->as.real = negative ? -degrees : degrees;
        return v;
    }
    if (p->lex.kind != NMF_TOKEN_REAL)
        return integer_value(p, negative, begin, false);
    const char *text = number_text(p);
    if (!text)
        return NULL;
    char *end = NULL;
    errno = 0;
    double x = nmf_strtod_c(text, &end);
    if (errno || !end || *end || !isfinite(x)) {
        fail(p, "Invalid finite real literal");
        return NULL;
    }
    advance(p);
    nmf_ast_value_t *v = new_value(p, NMF_VALUE_REAL, begin);
    if (v) {
        v->as.real = negative ? -x : x;
        const float nearest = (float)x;
        if (isfinite(nearest) && x != nearest) {
            float adjacent = nextafterf(nearest, x > nearest ? INFINITY : -INFINITY);
            if (x == ((double)nearest + adjacent) * 0.5)
                v->decimal = text;
        }
    }
    return v;
}

/* bytes"00ff" or guid"01234567-89abcdef"; the prefix was just consumed. */
static nmf_ast_value_t *tagged_literal(parser_t *p, bool guid, size_t begin, size_t prefix_end)
{
    if (p->failed)
        return NULL;
    if (p->lex.span.begin != prefix_end || p->lex.kind != NMF_TOKEN_STRING ||
        memchr(token_text(p), '\\', token_size(p))) {
        fail(p, "%s must be followed directly by a quoted string without escapes",
             guid ? "guid" : "bytes");
        return NULL;
    }
    nmf_ast_name_t digits;
    if (!string(p, &digits))
        return NULL;
    size_t n = digits.text.size;
    const char *text = digits.text.data;
    bool valid = guid ? n == 17 && text[8] == '-' : n % 2 == 0;
    for (size_t i = 0; valid && i < n; i++)
        valid = (guid && i == 8) || nmf_ascii_hex(text[i]);
    if (!valid) {
        fail_at(p, digits.span, guid ? "A GUID literal is two groups of eight hexadecimal digits"
                                     : "A bytes literal is pairs of hexadecimal digits");
        return NULL;
    }
    char *lower = allocate(p, n + 1);
    nmf_ast_value_t *v = lower ? new_value(p, guid ? NMF_VALUE_GUID : NMF_VALUE_BYTES, begin) : NULL;
    if (!v)
        return NULL;
    for (size_t i = 0; i < n; i++)
        lower[i] = (char)nmf_ascii_lower(text[i]);
    v->as.text = (nmf_text_t){lower, n};
    return v;
}

static nmf_ast_value_t *array_value(parser_t *p, unsigned depth, size_t begin)
{
    struct {
        nmf_ast_value_t **items;
        size_t count, capacity;
    } items = {0};
    while (!p->failed && p->lex.kind != ']') {
        nmf_ast_value_t *item = value(p, depth + 1);
        if (!item)
            return NULL;
        PUSH(p, items, item);
        if (!take(p, ','))
            break;
    }
    if (!need(p, ']'))
        return NULL;
    nmf_ast_value_t *v = new_value(p, NMF_VALUE_ARRAY, begin);
    if (v) {
        v->as.array.items = items.items;
        v->as.array.count = items.count;
    }
    return v;
}

typedef enum { VALUE_ARGS, COMPONENT_ARGS, ACTION_ARGS, BUNDLE_ARGS, CELL_ARGS } arg_site_t;

static nmf_ast_expr_t *selector(parser_t *p, unsigned depth);
static nmf_ast_expr_t *actual(parser_t *p, unsigned depth, arg_site_t site);

/* Keep the literal representation for saved records, including nested
 * arrays. An expression is evaluated later in the declaration's scope. */
static nmf_ast_value_t *as_field(parser_t *p, nmf_ast_expr_t *e)
{
    if (!e || p->failed)
        return NULL;
    if (e->kind == NMF_EXPR_VALUE && !e->mode)
        return e->as.value;
    if (e->kind == NMF_EXPR_LIST && !e->mode) {
        bool any_mode = false;
        for (size_t i = 0; i < e->as.list.count; ++i)
            any_mode |= e->as.list.items[i] && e->as.list.items[i]->mode != NMF_ARG_VALUE;
        if (!any_mode) {
            nmf_ast_value_t *list = new_value(p, NMF_VALUE_ARRAY, e->span.begin);
            if (!list)
                return NULL;
            list->span = e->span;
            list->as.array.count = e->as.list.count;
            if (e->as.list.count) {
                list->as.array.items = allocate(p, sizeof(*list->as.array.items) * e->as.list.count);
                if (!list->as.array.items)
                    return NULL;
                for (size_t i = 0; i < e->as.list.count; ++i)
                    if (!(list->as.array.items[i] = as_field(p, e->as.list.items[i])))
                        return NULL;
            }
            return list;
        }
    }
    nmf_ast_value_t *v = new_value(p, NMF_VALUE_EXPRESSION, e->span.begin);
    if (v)
        v->as.expression = e;
    return v;
}

static nmf_ast_value_t *field_expression(parser_t *p, unsigned depth)
{
    if (depth + p->field_depth >= VALUE_DEPTH) {
        fail(p, "Values are nested too deeply");
        return NULL;
    }
    ++p->field_depth;
    nmf_ast_value_t *v = as_field(p, p->bundle_arg_depth ? actual(p, 0, BUNDLE_ARGS) : selector(p, 0));
    --p->field_depth;
    return v;
}

/* The field arrays grow in the parser arena. Store a stable text key,
 * independent of their current allocation, for each distinct spelling. */
static bool unique_field(parser_t *p, nmf_set_t *keys, nmf_ast_name_t key, bool object)
{
    nmf_text_t *text = allocate(p, sizeof(*text));
    if (!text)
        return false;
    *text = key.text;
    const void *entry = nmf_set_add(keys, nmf_hash_text(*text), text);
    if (!entry)
        out_of_memory(p);
    else if (entry != text) {
        if (object)
            fail_at(p, key.span, "Duplicate object field '%s'", text->data);
        else
            fail_at(p, key.span, "Duplicate record key");
    }
    return entry == text;
}

static bool record_has_with(nmf_lexer_t look)
{
    unsigned nesting = 0;
    bool any = false;
    while (!look.error && look.kind != NMF_TOKEN_END) {
        if (!nesting && (look.kind == '}' || look.kind == ':' || look.kind == ',' || look.kind == ';'))
            return false;
        if (!nesting && any && nmf_lexer_is(&look, "with"))
            return true;
        if (look.kind == '[' || look.kind == '(' || look.kind == '{')
            ++nesting;
        else if (look.kind == ']' || look.kind == ')' || look.kind == '}') {
            if (!nesting)
                return false;
            --nesting;
        }
        any = true;
        nmf_lexer_next(&look);
    }
    return false;
}

static nmf_ast_value_t *record_value(parser_t *p, unsigned depth, size_t begin)
{
    nmf_ast_expr_t *base = NULL;
    if (record_has_with(p->lex)) {
        ++p->field_depth;
        base = selector(p, 0);
        --p->field_depth;
        if (!base || !need_word(p, "with"))
            return NULL;
    }
    nmf_set_t keys = {.arena = p->arena, .same = nmf_set_same_text};
    struct {
        nmf_ast_field_t *items;
        size_t count, capacity;
    } fields = {0};
    struct {
        nmf_span_t *items;
        size_t count, capacity;
    } spans = {0};
    while (!p->failed && p->lex.kind != '}') {
        nmf_ast_name_t key = {0};
        bool have = false;
        if (p->lex.kind == NMF_TOKEN_IDENTIFIER) {
            key = word_name(p);
            have = key.text.data != NULL;
        } else if (p->lex.kind == NMF_TOKEN_STRING)
            have = string(p, &key);
        else {
            fail_found(p, "Expected a record key but found %s");
            break;
        }
        if (!have || !unique_field(p, &keys, key, false))
            break;
        if (!key.text.size || key.text.data[0] == '$' || has_nul(key.text)) {
            fail_at(p, key.span, "A record key cannot be empty, start with '$' or contain NUL");
            break;
        }
        if (!need(p, ':'))
            break;
        nmf_ast_value_t *item = field_expression(p, depth);
        if (!item)
            break;
        nmf_ast_field_t field = {key.text, item};
        PUSH(p, fields, field);
        PUSH(p, spans, key.span);
        if (!take(p, ','))
            break;
    }
    if (base && !fields.count && !p->failed)
        fail(p, "Expected at least one record field override after 'with'");
    if (!need(p, '}'))
        return NULL;
    nmf_ast_value_t *v = new_value(p, NMF_VALUE_RECORD, begin);
    if (v) {
        v->record_base = base;
        v->record_key_spans = spans.items;
        v->as.record.fields = fields.items;
        v->as.record.count = fields.count;
    }
    return v;
}

static nmf_ast_value_t *value(parser_t *p, unsigned depth)
{
    if (p->failed)
        return NULL;
    if (depth > VALUE_DEPTH) {
        fail(p, "Values are nested too deeply");
        return NULL;
    }
    size_t begin = p->lex.span.begin;
    int kind = p->lex.kind;
    if (kind == NMF_TOKEN_TIME || kind == NMF_TOKEN_ANGLE || kind == NMF_TOKEN_REAL || kind == '-')
        return signed_number(p);
    if (kind == NMF_TOKEN_INTEGER)
        return integer_value(p, false, begin, false);
    if (kind == NMF_TOKEN_STRING) {
        nmf_ast_name_t text;
        if (!string(p, &text))
            return NULL;
        nmf_ast_value_t *v = new_value(p, NMF_VALUE_STRING, begin);
        if (v)
            v->as.text = text.text;
        return v;
    }
    if (at_word(p, "true") || at_word(p, "false")) {
        bool truth = at_word(p, "true");
        advance(p);
        nmf_ast_value_t *v = new_value(p, NMF_VALUE_BOOL, begin);
        if (v)
            v->as.boolean = truth;
        return v;
    }
    if (word(p, "none"))
        return new_value(p, NMF_VALUE_NONE, begin);
    if (at_word(p, "bytes") || at_word(p, "guid")) {
        bool guid = at_word(p, "guid");
        size_t prefix_end = p->lex.span.end;
        advance(p);
        return tagged_literal(p, guid, begin, prefix_end);
    }
    if (take(p, '['))
        return array_value(p, depth, begin);
    if (take(p, '{'))
        return record_value(p, depth, begin);
    fail_found(p, "Expected a literal value but found %s");
    return NULL;
}

/* ---- Expressions ------------------------------------------------------- */

static nmf_ast_expr_t *expression(parser_t *p, unsigned depth, int minimum);

static nmf_ast_expr_t *selector(parser_t *p, unsigned depth)
{
    return expression(p, depth, 0);
}
static nmf_ast_expr_t *new_expr(parser_t *p, nmf_expr_kind_t kind, size_t begin)
{
    nmf_ast_expr_t *e = allocate(p, sizeof(*e));
    if (e) {
        e->kind = kind;
        e->span = span_from(p, begin);
    }
    return e;
}
static nmf_ast_expr_t *value_expr(parser_t *p, nmf_ast_value_t *v)
{
    nmf_ast_expr_t *e = v ? new_expr(p, NMF_EXPR_VALUE, v->span.begin) : NULL;
    if (e)
        e->as.value = v;
    return e;
}
static nmf_ast_expr_t *record_literal(parser_t *p);
static nmf_ast_expr_t *path(parser_t *p, unsigned depth, nmf_ast_name_t name, nmf_ast_expr_t *base,
                            bool port_lanes);

#include "arguments_parse.inc"

/* Arguments up to the closing parenthesis, which is left for the caller. */
static nmf_ast_arguments_t arguments(parser_t *p, unsigned depth, arg_site_t site)
{
    struct {
        nmf_ast_argument_t *items;
        size_t count, capacity;
    } list = {0};
    while (!p->failed && p->lex.kind != ')') {
        /* A WORD key may also spell a literal (true, false or none). */
        nmf_lexer_t ahead = p->lex;
        nmf_lexer_next(&ahead);
        nmf_ast_argument_t argument = {0};
        bool simple_key = (p->lex.kind == NMF_TOKEN_IDENTIFIER || p->lex.kind == NMF_TOKEN_STRING) &&
                          ahead.kind == ':';
        if (simple_key) {
            nmf_ast_name_t key;
            if (p->lex.kind == NMF_TOKEN_IDENTIFIER)
                key = word_name(p);
            else if (!string(p, &key))
                break;
            if (!key.text.size || has_nul(key.text)) {
                fail_at(p, key.span, "An argument key cannot be empty or contain NUL");
                break;
            }
            argument.value = new_expr(p, NMF_EXPR_PATH, key.span.begin);
            if (argument.value)
                argument.value->as.path.name = key;
        } else {
            unsigned saved = p->cell_depth;
            if (site == CELL_ARGS && !list.count)
                p->cell_depth = depth + 1;
            argument.value = selector(p, depth);
            p->cell_depth = saved;
        }
        if (take(p, ':')) {
            const nmf_ast_expr_t *key = argument.value;
            if (key && !simple_key && !(site == COMPONENT_ARGS && lane_label(key)))
                fail_at(p, key->span, "An argument's key is a name or a quoted name");
            argument.key = argument.value;
            argument.value = actual(p, depth, site);
            if (nmf_selector_file_id_key(key) && argument.value &&
                argument.value->kind == NMF_EXPR_VALUE && argument.value->as.value->kind == NMF_VALUE_WIDE)
                fail_at(p, argument.value->span, "Integer does not fit a 32-bit field");
        }
        PUSH(p, list, argument);
        if (!take(p, ','))
            break;
    }
    return (nmf_ast_arguments_t){list.items, list.count};
}

static bool port_lane(nmf_text_t name)
{
    static const char *const lanes[] = {"in", "out", "pin", "pout", "local", "setting", "target"};
    for (size_t i = 0; i < sizeof(lanes) / sizeof(*lanes); i++)
        if (strlen(lanes[i]) == name.size && !memcmp(name.data, lanes[i], name.size))
            return true;
    return false;
}

static bool next_word(const parser_t *p, const char *text)
{
    nmf_lexer_t ahead = p->lex;
    nmf_lexer_next(&ahead);
    return nmf_lexer_is(&ahead, text);
}

#include "generic_parse.inc"

/* A name followed by calls, indices and members. */
static nmf_ast_expr_t *path(parser_t *p, unsigned depth, nmf_ast_name_t name, nmf_ast_expr_t *base,
                            bool port_lanes)
{
    struct {
        nmf_ast_postfix_t *items;
        size_t count, capacity;
    } chain = {0};
    nmf_type_args_t *explicit_types = NULL;
    bool called = false;
    bool action_call = p->action_call;
    p->action_call = false;
    if (base && base->kind == NMF_EXPR_PATH && !base->value_expr && !base->type_args) {
        name = base->as.path.name;
        for (size_t i = 0; i < base->as.path.count; ++i) {
            nmf_ast_postfix_t step = base->as.path.postfix[i];
            called |= step.kind == NMF_POSTFIX_CALL;
            PUSH(p, chain, step);
        }
        base = base->as.path.base;
    }
    for (;;) {
        nmf_ast_postfix_t step = {0};
        if (p->lex.kind == NMF_TOKEN_SPECIALIZE) {
            if (base || called || chain.count > 1 || (chain.count && chain.items[0].kind != NMF_POSTFIX_MEMBER)) {
                fail(p, "Only a source operation name can take explicit type arguments");
                break;
            }
            p->extensions = true;
            explicit_types = type_list(p, true, depth);
            if (p->lex.kind != '(')
                fail(p, "Expected '(' after explicit type arguments");
        }
        if (depth == 1 && p->lex.kind == '(' &&
            (p->emitter || (p->receiver && next_word(p, "let"))))
            break;
        if (take(p, '(')) {
            if (called) {
                fail(p, "A path can contain only one call");
                break;
            }
            called = true;
            step.kind = NMF_POSTFIX_CALL;
            bool cell = !chain.count && !base && !name.quoted &&
                        (nmf_text_is(name.text, "fetch") || nmf_text_is(name.text, "store"));
            step.as.call = arguments(p, depth + 1, action_call ? ACTION_ARGS : cell ? CELL_ARGS : VALUE_ARGS);
            need(p, ')');
        } else if (take(p, '[')) {
            step.kind = NMF_POSTFIX_INDEX;
            if (!port_lanes && p->lex.kind != NMF_TOKEN_INTEGER) {
                fail(p, "Expected a nonnegative integer field index");
                break;
            }
            step.as.index = selector(p, depth + 1);
            if (p->lex.kind == ',' && p->cell_depth && p->cell_depth == depth) {
                p->extensions = true;
                advance(p);
                identifier(p, &step.column);
            }
            need(p, ']');
        } else if (take(p, '.')) {
            if (p->lex.kind != NMF_TOKEN_IDENTIFIER && p->lex.kind != NMF_TOKEN_STRING) {
                fail_found(p, "Expected a member name but found %s");
                break;
            }
            nmf_ast_name_t member = {0};
            bool have = true;
            if (p->lex.kind == NMF_TOKEN_STRING)
                have = string(p, &member);
            else
                member = word_name(p);
            if (!have)
                break;
            if (!member.text.size || has_nul(member.text)) {
                fail_at(p, member.span, "A member name cannot be empty or contain NUL");
                break;
            }
            if (port_lanes && !member.quoted && port_lane(member.text) && take(p, '[')) {
                step.kind = NMF_POSTFIX_PORT;
                step.as.port.lane = member;
                step.as.port.index = selector(p, depth + 1);
                need(p, ']');
                PUSH(p, chain, step);
                continue;
            }
            step.kind = NMF_POSTFIX_MEMBER;
            step.as.member = member;
        } else
            break;
        PUSH(p, chain, step);
    }
    nmf_ast_expr_t *e = new_expr(p, NMF_EXPR_PATH, name.span.begin);
    if (e) {
        e->type_args = explicit_types;
        e->as.path.name = name;
        e->as.path.base = base;
        e->as.path.postfix = chain.items;
        e->as.path.count = chain.count;
    }
    return e;
}

/* An identity is not a value path. Keep segment boundaries even when a
 * quoted segment contains a dot. Storage paths are parsed separately. */
static nmf_ast_value_t *identity_ref(parser_t *p)
{
    size_t begin = p->lex.span.begin;
    nmf_ast_name_t first, second;
    if (!need(p, '&') || !structural_name(p, &first))
        return NULL;
    nmf_text_t name = first.text;
    if (take(p, '.')) {
        if (first.quoted) {
            fail_at(p, first.span, "A module qualifier must be an identifier");
            return NULL;
        }
        if (!structural_name(p, &second))
            return NULL;
        size_t size = first.text.size + 1 + second.text.size;
        char *joined = allocate(p, size + 1);
        if (!joined)
            return NULL;
        memcpy(joined, first.text.data, first.text.size);
        memcpy(joined + first.text.size + 1, second.text.data, second.text.size);
        name = (nmf_text_t){joined, size};
    }
    nmf_ast_value_t *v = new_value(p, NMF_VALUE_REF, begin);
    if (v)
        v->as.text = name;
    return v;
}

static bool tagged_prefix(const parser_t *p)
{
    return (at_word(p, "bytes") || at_word(p, "guid")) && p->lex.span.end < p->lex.source.size &&
           p->lex.source.text[p->lex.span.end] == '"';
}

static nmf_ast_expr_t *primary(parser_t *p, unsigned depth)
{
    if (p->failed)
        return NULL;
    if (depth > EXPRESSION_DEPTH) {
        fail(p, "Expressions are nested too deeply");
        return NULL;
    }
    size_t begin = p->lex.span.begin;
    int kind = p->lex.kind;
    if (kind == '&')
        return value_expr(p, identity_ref(p));
    if (kind == '!' || kind == '+' || kind == '-') {
        if (kind == '-') {
            /* A minus sign before a number belongs to the literal. Trivia
             * is not significant; parentheses distinguish unary minus. */
            nmf_lexer_t ahead = p->lex;
            nmf_lexer_next(&ahead);
            if (ahead.kind == NMF_TOKEN_INTEGER) {
                advance(p);
                return value_expr(p, integer_value(p, true, begin, !p->field_depth));
            }
            if (ahead.kind == NMF_TOKEN_REAL ||
                ahead.kind == NMF_TOKEN_TIME || ahead.kind == NMF_TOKEN_ANGLE)
                return value_expr(p, value(p, 0));
        }
        advance(p);
        nmf_ast_expr_t *operand = expression(p, depth + 1, NMF_PREC_UNARY);
        nmf_ast_expr_t *e = new_expr(p, NMF_EXPR_UNARY, begin);
        if (e) {
            e->as.unary.op = (char)kind;
            e->as.unary.operand = operand;
        }
        return e;
    }
    if (take(p, '(')) {
        nmf_ast_expr_t *inner = selector(p, depth + 1);
        if (need(p, ')') && inner && p->source) {
            nmf_grouping_t *grouping = allocate(p, sizeof(*grouping));
            if (grouping) {
                grouping->span = span_from(p, begin);
                grouping->inner = inner->grouping;
                inner->grouping = grouping;
            }
        }
        return inner;
    }
    if (take(p, '[')) {
        struct {
            nmf_ast_expr_t **items;
            size_t count, capacity;
        } list = {0};
        while (!p->failed && p->lex.kind != ']') {
            nmf_ast_expr_t *item = selector(p, depth + 1);
            if (item)
                PUSH(p, list, item);
            if (!take(p, ','))
                break;
        }
        need(p, ']');
        nmf_ast_expr_t *e = new_expr(p, NMF_EXPR_LIST, begin);
        if (e) {
            e->as.list.items = list.items;
            e->as.list.count = list.count;
        }
        return e;
    }
    if (kind == NMF_TOKEN_INTEGER)
        return value_expr(p, integer_value(p, false, begin, !p->field_depth));
    if (kind == NMF_TOKEN_REAL || kind == NMF_TOKEN_TIME ||
        kind == NMF_TOKEN_ANGLE || kind == '{' || at_word(p, "true") || at_word(p, "false") || at_word(p, "none") || tagged_prefix(p))
        return value_expr(p, value(p, 0));
    if (kind != NMF_TOKEN_IDENTIFIER && kind != NMF_TOKEN_STRING) {
        fail_found(p, "Expected an expression but found %s");
        return NULL;
    }
    nmf_ast_name_t name = {0};
    if (at_word(p, "make") && value_head(p))
        return algebraic(p, depth, true);
    if (at_word(p, "match"))
        return algebraic(p, depth, false);
    if (kind == NMF_TOKEN_STRING) {
        bool have = string(p, &name);
        /* A quoted name is a path when a member or a call follows it, as a
         * bare one is; otherwise it is a string. */
        if (p->lex.kind != '.' && p->lex.kind != '(' && p->lex.kind != NMF_TOKEN_SPECIALIZE) {
            nmf_ast_value_t *v = have ? new_value(p, NMF_VALUE_STRING, begin) : NULL;
            if (v)
                v->as.text = name.text;
            return value_expr(p, v);
        }
        if (!have || !name.text.size || has_nul(name.text)) {
            fail_at(p, name.span, "A path name cannot be empty or contain NUL");
            return NULL;
        }
    } else
        name = word_name(p);
    return path(p, depth, name, NULL, true);
}

/* Sidecar maps count '-' and '>' separately. Require a contiguous arrow
 * without changing token offsets in existing maps. */
static bool at_arrow(const parser_t *p)
{
    return p->lex.kind == '-' && p->lex.cursor < p->lex.source.size &&
           p->lex.source.text[p->lex.cursor] == '>';
}

static bool arrow(parser_t *p)
{
    nmf_span_t minus = p->lex.span;
    if (!take(p, '-')) {
        fail_found(p, "Expected '->' but found %s");
        return false;
    }
    if (p->lex.kind == '>' && minus.end != p->lex.span.begin) {
        fail_at(p, minus, "Expected '->' without whitespace or comments");
        return false;
    }
    return need(p, '>');
}

static nmf_ast_expr_t *expression(parser_t *p, unsigned depth, int minimum)
{
    size_t begin = p->lex.span.begin;
    nmf_ast_expr_t *left = primary(p, depth + 1);
    bool payload = !depth && p->lex.kind == '(' &&
                   (p->emitter || (p->receiver && next_word(p, "let")));
    if (left && !p->failed && !payload && (p->lex.kind == '.' || p->lex.kind == '[' || p->lex.kind == '(')) {
        if (p->lex.kind == '(' && left->kind == NMF_EXPR_VALUE && left->as.value->kind == NMF_VALUE_STRING)
            fail(p, "A parenthesized string is not callable");
        nmf_ast_name_t head = {.text = {"", 0}, .span = left->span};
        left = path(p, depth + 1, head, left, true);
    }
    while (!p->failed) {
        const char *op = NULL;
        int level = nmf_binary_token(p->lex.kind, &op);
        /* A connection arrow belongs to the declaration, not to subtraction. */
        if (at_arrow(p))
            break;
        if (level < minimum)
            break;
        advance(p);
        nmf_ast_expr_t *right = expression(p, depth + 1, level + 1);
        nmf_ast_expr_t *e = new_expr(p, NMF_EXPR_BINARY, begin);
        if (e) {
            e->as.binary.op = op;
            e->as.binary.left = left;
            e->as.binary.right = right;
        }
        left = e;
    }
    if (!minimum && take(p, '?')) {
        nmf_ast_expr_t *then = selector(p, depth + 1);
        need(p, ':');
        nmf_ast_expr_t *otherwise = selector(p, depth + 1);
        nmf_ast_expr_t *e = new_expr(p, NMF_EXPR_CONDITIONAL, begin);
        if (e) {
            e->as.conditional.condition = left;
            e->as.conditional.then = then;
            e->as.conditional.otherwise = otherwise;
        }
        left = e;
    }
    return left;
}

/* ---- Type names -------------------------------------------------------- */

static bool type_segment(parser_t *p, nmf_ast_name_t *out)
{
    if (p->lex.kind == NMF_TOKEN_STRING) {
        if (!string(p, out))
            return false;
        if (!out->text.size)
            fail_at(p, out->span, "A type name cannot be empty");
        else if (has_nul(out->text))
            fail_at(p, out->span, "A type name cannot contain NUL");
        return !p->failed;
    }
    if (p->lex.kind != NMF_TOKEN_IDENTIFIER) {
        fail_found(p, "Expected a type name but found %s");
        return false;
    }
    *out = word_name(p);
    return out->text.data != NULL;
}

/* A qualified catalog or template name. A quoted last segment permits names
 * with spaces; whether a namespace exists is decided later. */
static nmf_ast_type_name_t type_name(parser_t *p)
{
    struct {
        nmf_ast_name_t *items;
        size_t count, capacity;
    } segments = {0};
    nmf_ast_name_t leaf = {0};
    bool quoted = p->lex.kind == NMF_TOKEN_STRING;
    bool have = type_segment(p, &leaf);
    while (!p->failed && take(p, '.')) {
        if (quoted) {
            fail(p, "A quoted type name must be the final segment");
            break;
        }
        if (have && nmf_reserved_word(leaf.text.data, leaf.text.size)) {
            fail_at(p, leaf.span, "A type qualifier cannot be a reserved word");
            break;
        }
        if (have)
            PUSH(p, segments, leaf);
        quoted = p->lex.kind == NMF_TOKEN_STRING;
        have = type_segment(p, &leaf);
    }
    if (have && !leaf.quoted && nmf_reserved_word(leaf.text.data, leaf.text.size))
        fail_at(p, leaf.span, "A reserved word must be quoted in a type name");
    if (have && !p->failed)
        PUSH(p, segments, leaf);
    return (nmf_ast_type_name_t){segments.items, segments.count};
}

static const nmf_ast_value_t *prototype_selector(parser_t *p, nmf_ast_type_name_t *type,
                                                nmf_guid_t *guid)
{
    if (p->failed || type->count != 1 || type->segments[0].quoted ||
        !nmf_text_is(type->segments[0].text, "prototype") || p->lex.kind != '<')
        return NULL;
    nmf_lexer_t token = p->lex;
    nmf_lexer_next(&token);
    /* A complete type-name prefix selects the block form, including
     * prototype<guid>. Damaged GUID literals retain selector diagnostics. */
    if (token.kind == NMF_TOKEN_IDENTIFIER || token.kind == NMF_TOKEN_STRING) {
        nmf_lexer_next(&token);
        if (token.kind == '>' || token.kind == ',' || token.kind == '.')
            return NULL;
    }
    advance(p);
    if (!at_word(p, "guid")) {
        fail_found(p, "Expected a GUID literal but found %s");
        return NULL;
    }
    const nmf_ast_value_t *literal = value(p, 0);
    if (!literal)
        return NULL;
    if (!nmf_ast_guid(literal, guid) || !(guid->d1 || guid->d2)) {
        fail_at(p, literal->span, "A prototype GUID cannot be zero");
        return NULL;
    }
    *type = (nmf_ast_type_name_t){0};
    return need(p, '>') ? literal : NULL;
}

/* A type where a declared type may be named: `Name`, or `Qualifier.Name` for
 * one at the top level of a library imported under that alias, or of this
 * file (`file`). */
static bool qualified_type(parser_t *p, nmf_ast_type_ref_t *out)
{
    size_t begin = p->lex.span.begin;
    nmf_ast_type_name_t type = type_name(p);
    if (p->failed)
        return false;
    if (type.count != 1 && type.count != 2) {
        fail_at(p, span_from(p, begin), "A type is named 'Name' or 'Qualifier.Name'");
        return false;
    }
    out->args = NULL;
    out->qualifier = type.count == 2 ? type.segments[0] : (nmf_ast_name_t){0};
    out->name = type.segments[type.count - 1];
    return true;
}

/* A type where only the language's or the host's are named: one name. */
static bool single_type(parser_t *p, nmf_ast_name_t *out)
{
    size_t begin = p->lex.span.begin;
    nmf_ast_type_ref_t type;
    if (!qualified_type(p, &type))
        return false;
    if (type.qualifier.text.data) {
        fail_at(p, span_from(p, begin), "A qualified type name is not supported here");
        return false;
    }
    *out = type.name;
    return true;
}

/* An attribute whose value is a type, named as in a type's place. */
static nmf_ast_value_t *type_value(parser_t *p)
{
    size_t begin = p->lex.span.begin;
    nmf_ast_type_ref_t type;
    if (!qualified_type(p, &type))
        return NULL;
    nmf_ast_value_t *v = new_value(p, NMF_VALUE_TYPE, begin);
    if (v)
        v->as.type = type;
    return v;
}

/* ---- Statements -------------------------------------------------------- */

static nmf_ast_block_t block(parser_t *p, unsigned depth);

static nmf_ast_expr_t *header_expr(parser_t *p)
{
    nmf_ast_expr_t *e = selector(p, 0);
    const nmf_ast_expr_t *match = e && !p->failed && !e->grouping ? nmf_ast_header_match(e) : NULL;
    if (match)
        fail_at(p, match->span, "Parenthesize match in a statement header");
    return e;
}

static nmf_ast_range_t range(parser_t *p)
{
    nmf_ast_range_t r = {.start = header_expr(p)};
    r.inclusive = p->lex.kind == NMF_TOKEN_RANGE_INCLUSIVE;
    if (!take(p, NMF_TOKEN_RANGE) && !take(p, NMF_TOKEN_RANGE_INCLUSIVE))
        fail_found(p, "Expected '..' or '..=' but found %s");
    r.end = header_expr(p);
    /* Only a word after a complete end expression introduces the stride. */
    if (word(p, "step"))
        r.step = header_expr(p);
    return r;
}


/* A pulse name, a generated pulse or a terminal sibling pulse port.
 * Names, ordinals and aliases are resolved during checking. */
static bool pulse_path(const nmf_ast_expr_t *e, const char *lane)
{
    if (e && e->kind == NMF_EXPR_VALUE && e->as.value->kind == NMF_VALUE_STRING)
        return e->as.value->as.text.size && !has_nul(e->as.value->as.text);
    if (!e || e->kind != NMF_EXPR_PATH || e->as.path.base ||
        (!e->as.path.name.quoted &&
         nmf_reserved_word(e->as.path.name.text.data, e->as.path.name.text.size)))
        return false;
    size_t count = e->as.path.count;
    if (!count)
        return true;
    const nmf_ast_postfix_t *steps = e->as.path.postfix;
    const nmf_ast_postfix_t *last = &steps[count - 1];
    if (last->kind == NMF_POSTFIX_PORT) {
        for (size_t i = 0; i + 1 < count; ++i)
            if (steps[i].kind != NMF_POSTFIX_MEMBER && steps[i].kind != NMF_POSTFIX_INDEX)
                return false;
        return nmf_text_is(last->as.port.lane.text, lane);
    }
    if (last->kind == NMF_POSTFIX_MEMBER) {
        for (size_t i = 0; i < count; ++i) {
            if (steps[i].kind == NMF_POSTFIX_INDEX && i + 1 < count)
                ++i;
            if (steps[i].kind != NMF_POSTFIX_MEMBER)
                return false;
        }
        return true;
    }
    /* Each generator contributes an index followed by a declaration. */
    if (e->as.path.name.quoted || count % 2)
        return false;
    for (size_t i = 0; i < count; i += 2) {
        if (steps[i].kind != NMF_POSTFIX_INDEX || steps[i + 1].kind != NMF_POSTFIX_MEMBER)
            return false;
        nmf_ast_name_t member = steps[i + 1].as.member;
        if (member.quoted ? i + 2 != count || !member.text.size || has_nul(member.text)
                          : nmf_reserved_word(member.text.data, member.text.size))
            return false;
    }
    return true;
}

static bool event_shape(parser_t *p, const nmf_ast_expr_t *e)
{
    if (pulse_path(e, "out"))
        return true;
    /* A call or lifecycle member selects an event form by decoded name.
     * A quoted name on its own remains a pulse. */
    if (!e || e->kind != NMF_EXPR_PATH || e->as.path.base || e->as.path.count != 1)
        return false;
    const nmf_ast_postfix_t *step = e->as.path.postfix;
    nmf_text_t name = e->as.path.name.text;
    if (step->kind == NMF_POSTFIX_MEMBER && nmf_text_is(name, "lifecycle"))
        return nmf_text_is(step->as.member.text, "start") || nmf_text_is(step->as.member.text, "stop");
    if (step->kind != NMF_POSTFIX_CALL)
        return false;
    if (nmf_text_is(name, "message"))
        return true;
    nmf_ast_arguments_t args = step->as.call;
    bool edge = nmf_text_is(name, "rise") || nmf_text_is(name, "fall") || nmf_text_is(name, "change");
    if (!args.count || (!edge && !nmf_text_is(name, "any") && !nmf_text_is(name, "all")))
        return false;
    /* Pulse lists and edge events have their own productions. Check the
     * delimiter after the last argument, including any grouping and trivia. */
    const nmf_ast_expr_t *last = args.items[args.count - 1].value;
    nmf_lexer_t delimiter = p->lex;
    delimiter.cursor = last->grouping ? last->grouping->span.end : last->span.end;
    nmf_lexer_next(&delimiter);
    if (edge && delimiter.kind == ',') {
        fail_at(p, delimiter.span, "An edge event takes one expression and cannot have a trailing comma");
        return false;
    }
    if (edge)
        return args.count == 1 && !args.items[0].key;
    for (size_t i = 0; i < args.count; ++i)
        if (args.items[i].key || !pulse_path(args.items[i].value, "out"))
            return false;
    return true;
}

static nmf_ast_expr_t *head(parser_t *p)
{
    if (p->lex.kind == '{') {
        fail(p, "A record in a condition must be parenthesized");
        return NULL;
    }
    return header_expr(p);
}

/* After a block, "then" may instead be the next assignment target. */
static bool another_successor(const parser_t *p)
{
    nmf_lexer_t ahead = p->lex;
    nmf_lexer_next(&ahead);
    if (!nmf_lexer_is(&ahead, "out"))
        return false;
    nmf_lexer_next(&ahead);
    return ahead.kind == '[';
}

static void successors(parser_t *p, nmf_ast_stmt_t *s, unsigned depth)
{
    if (take(p, ';'))
        return;
    struct {
        nmf_ast_then_t *items;
        size_t count, capacity;
    } list = {0};
    do {
        size_t begin = p->lex.span.begin;
        if (!need_word(p, "then") || !need_word(p, "out") || !need(p, '['))
            return;
        nmf_ast_then_t t = {0};
        t.port = selector(p, 0);
        need(p, ']');
        t.body = block(p, depth + 1);
        t.span = span_from(p, begin);
        PUSH(p, list, t);
    } while (!p->failed && at_word(p, "then") && another_successor(p));
    s->thens = list.items;
    s->then_count = list.count;
}

/* The arrow of a value branch: `label => { ... }`. */
static void case_arrow(parser_t *p)
{
    if (!p->failed && p->lex.kind == ':')
        fail(p, "A case arm is written 'label => { ... }'");
    else if (!p->failed && !take(p, NMF_TOKEN_FAT_ARROW))
        fail_found(p, "Expected '=>' but found %s");
}

static void reject_via(parser_t *p)
{
    if (at_word(p, "via"))
        fail(p, "Unexpected via. Declare a node and activate it with a pulse connection or emit");
}

#include "actions_parse.inc"

static nmf_ast_stmt_t *statement(parser_t *p, unsigned depth)
{
    if (depth > BLOCK_DEPTH) {
        fail(p, "Statements are nested too deeply");
        return NULL;
    }
    size_t begin = p->lex.span.begin;
    nmf_ast_stmt_t s = {0};
    if (p->action && (at_word(p, "emit") || at_word(p, "update") || at_word(p, "after") ||
                      at_word(p, "goto") || at_word(p, "cancel"))) {
        fail(p, "A synchronous action cannot schedule work or update a batch");
        return NULL;
    }
    if (at_word(p, "match")) {
        match_statement(p, &s, depth);
    } else if (word(p, "if")) {
        nmf_ast_block_t *then, *otherwise;
        bool *has_else;
        if (word(p, "let")) {
            s.kind = NMF_STMT_IF_LET;
            if (word(p, "Err"))
                s.as.if_let.err = true;
            else if (!word(p, "Ok"))
                fail_found(p, "Expected Ok or Err but found %s");
            need(p, '(');
            binding_name(p, &s.as.if_let.name);
            need(p, ')');
            need(p, '=');
            s.action_call = at_word(p, "call");
            s.as.if_let.value = s.action_call ? action_invocation(p, true) : header_expr(p);
            then = &s.as.if_let.then;
            otherwise = &s.as.if_let.otherwise;
            has_else = &s.as.if_let.has_else;
        } else {
            /* The head ends where the block begins; parentheses around it are
             * an ordinary parenthesized expression. */
            s.kind = NMF_STMT_IF;
            s.as.branch.condition = head(p);
            reject_via(p);
            then = &s.as.branch.then;
            otherwise = &s.as.branch.otherwise;
            has_else = &s.as.branch.has_else;
        }
        *then = block(p, depth + 1);
        if (word(p, "else")) {
            *has_else = true;
            if (at_word(p, "if")) {
                nmf_ast_stmt_t *nested = statement(p, depth + 1);
                nmf_ast_stmt_t **items = nested ? allocate(p, sizeof(*items)) : NULL;
                if (items) {
                    items[0] = nested;
                    *otherwise = (nmf_ast_block_t){.items = items, .count = 1, .unbraced = true};
                }
            } else
                *otherwise = block(p, depth + 1);
        }
    } else if (word(p, "update")) {
        s.kind = NMF_STMT_UPDATE;
        s.as.update = block(p, depth + 1);
    } else if (word(p, "case")) {
        s.kind = NMF_STMT_CASE;
        s.as.select.value = head(p);
        reject_via(p);
        struct {
            nmf_ast_case_arm_t *items;
            size_t count, capacity;
        } arms = {0};
        need(p, '{');
        while (!p->failed && p->lex.kind != '}') {
            if (word(p, "default")) {
                case_arrow(p);
                s.as.select.has_default = true;
                s.as.select.fallback = block(p, depth + 1);
                break;
            }
            struct {
                nmf_ast_expr_t **items;
                size_t count, capacity;
            } labels = {0};
            do {
                nmf_ast_expr_t *label = selector(p, 0);
                if (label)
                    PUSH(p, labels, label);
            } while (take(p, ','));
            case_arrow(p);
            nmf_ast_case_arm_t arm = {labels.items, labels.count, block(p, depth + 1)};
            PUSH(p, arms, arm);
        }
        need(p, '}');
        s.as.select.arms = arms.items;
        s.as.select.arm_count = arms.count;
    } else if (word(p, "for")) {
        s.kind = NMF_STMT_FOR;
        identifier(p, &s.as.loop.name);
        need_word(p, "in");
        s.as.loop.range = range(p);
        /* What bounds a named endpoint may be a fact of the path that
         * reaches the range, which specialization alone follows. */
        for (int end = 0; end < 2 && !p->failed; ++end) {
            const nmf_ast_expr_t *x = end ? s.as.loop.range.end : s.as.loop.range.start;
            p->extensions |= x && x->kind == NMF_EXPR_PATH && !x->as.path.count && !x->as.path.base;
        }
        s.as.loop.body = block(p, depth + 1);
    } else if (word(p, "emit")) {
        s.kind = NMF_STMT_EMIT;
        p->emitter = true;
        s.as.emit = selector(p, 0);
        p->emitter = false;
        if (!p->failed && !pulse_path(s.as.emit, "in"))
            fail_at(p, s.as.emit->span, "Expected a pulse output after emit");
        if (p->lex.kind == '(') {
            p->extensions = true;
            if (!p->failed && !payload_endpoint(s.as.emit, "in"))
                fail(p, "Expected an event endpoint before the payload");
            advance(p);
            s.payload = selector(p, 0);
            need(p, ')');
            need(p, ';');
        } else {
            s.loops = word(p, "loops");
            successors(p, &s, depth);
        }
    } else if (at_word(p, "call")) {
        s.kind = NMF_STMT_CALL;
        s.as.call = action_invocation(p, false);
        result_guard(p, &s, depth);
    } else if (at_word(p, "store") && followed_by(p, '(')) {
        p->extensions = true;
        s.kind = NMF_STMT_WRITE;
        s.as.call = selector(p, 0);
        if (!p->failed && !cell_operation(s.as.call))
            fail(p, "Expected a standalone store operation");
        result_guard(p, &s, depth);
    } else if (word(p, "after")) {
        s.kind = NMF_STMT_AFTER;
        structural_name(p, &s.as.after.name);
        need(p, '(');
        s.as.after.arguments = arguments(p, 0, VALUE_ARGS);
        if (!p->failed && (!s.as.after.arguments.count || s.as.after.arguments.items[0].key))
            fail(p, "An after registration takes the duration first");
        for (size_t i = 1; !p->failed && i < s.as.after.arguments.count; ++i)
            if (!s.as.after.arguments.items[i].key)
                fail_at(p, s.as.after.arguments.items[i].value->span,
                        "A timer argument needs a parameter name");
        need(p, ')');
        need(p, ';');
    } else if (at_word(p, "goto") || at_word(p, "cancel")) {
        s.kind = at_word(p, "goto") ? NMF_STMT_GOTO : NMF_STMT_CANCEL;
        advance(p);
        structural_name(p, &s.as.target);
        need(p, ';');
    } else if (word(p, "return")) {
        s.kind = NMF_STMT_RETURN;
        if (p->action && p->lex.kind != ';')
            s.payload = selector(p, 0);
        need(p, ';');
    } else if (at_word(p, "reject") && followed_by(p, ';')) {
        if (!p->action) {
            fail(p, "Only a synchronous action may reject");
            return NULL;
        }
        s.kind = NMF_STMT_REJECT;
        advance(p);
        need(p, ';');
    } else if (word(p, "let")) {
        s.kind = NMF_STMT_LET;
        if (!value_binding(p, &s.as.let.name, &s.unpack))
            return NULL;
        if (!s.unpack && take(p, ':') && value_type(p, &s.as.let.annotation))
            s.as.let.type = s.as.let.annotation.name;
        need(p, '=');
        s.action_call = at_word(p, "call");
        s.as.let.value = s.action_call ? action_invocation(p, true) : selector(p, 0);
        reject_via(p);
        result_guard(p, &s, depth);
    } else {
        s.kind = NMF_STMT_ASSIGN;
        if (structural_name(p, &s.as.assign.name) && p->action && p->lex.kind == '.') {
            nmf_ast_expr_t *place = path(p, 0, s.as.assign.name, NULL, true);
            for (size_t i = 0; place && i < place->as.path.count; ++i)
                if (place->as.path.postfix[i].kind != NMF_POSTFIX_MEMBER)
                    fail_at(p, place->span, "Expected a graph parameter path");
            s.as.assign.place = place;
        }
        if (at_arrow(p))
            fail(p, "Pulse connections belong in the graph body. Use emit in a handler");
        if (p->lex.kind == NMF_TOKEN_COMPOUND_ASSIGN) {
            s.as.assign.compound = *token_text(p);
            advance(p);
        } else
            need(p, '=');
        s.as.assign.value = selector(p, 0);
        reject_via(p);
        need(p, ';');
    }
    nmf_ast_stmt_t *out = allocate(p, sizeof(*out));
    if (out) {
        *out = s;
        out->span = span_from(p, begin);
    }
    return out;
}

static nmf_ast_block_t block(parser_t *p, unsigned depth)
{
    struct {
        nmf_ast_stmt_t **items;
        size_t count, capacity;
    } body = {0};
    if (!need(p, '{'))
        return (nmf_ast_block_t){0};
    while (!p->failed && p->lex.kind != '}') {
        nmf_ast_stmt_t *s = statement(p, depth);
        if (s)
            PUSH(p, body, s);
    }
    need(p, '}');
    return (nmf_ast_block_t){.items = body.items, .count = body.count};
}

/* ---- Declarations inside a graph --------------------------------------- */

static bool ref_object(const parser_t *p)
{
    return at_word(p, "node") || at_word(p, "graph") || at_word(p, "edge") ||
           at_word(p, "parameter") || at_word(p, "object");
}

/* extern object name: Type = selector;  or  extern array name = selector { column ... } */
static void external(parser_t *p, nmf_ast_item_t *item)
{
    if (word(p, "object")) {
        item->kind = NMF_ITEM_EXTERN_OBJECT;
        identifier(p, &item->as.extern_object.name);
        need(p, ':');
        single_type(p, &item->as.extern_object.type);
        need(p, '=');
        item->as.extern_object.value = selector(p, 0);
        need(p, ';');
        return;
    }
    item->kind = NMF_ITEM_EXTERN_ARRAY;
    need_word(p, "array");
    identifier(p, &item->as.extern_array.name);
    need(p, '=');
    item->as.extern_array.object = selector(p, 0);
    struct {
        nmf_ast_column_t *items;
        size_t count, capacity;
    } columns = {0};
    need(p, '{');
    while (!p->failed && p->lex.kind != '}') {
        nmf_ast_column_t column = {0};
        need_word(p, "column");
        structural_name(p, &column.name);
        need(p, ':');
        single_type(p, &column.type);
        need(p, ';');
        PUSH(p, columns, column);
    }
    need(p, '}');
    item->as.extern_array.columns = columns.items;
    item->as.extern_array.column_count = columns.count;
}

/* Script instances only take named arguments. A node can also take a
 * compact positional list. Only the first argument selects the form. */
static nmf_ast_arguments_t type_arguments(parser_t *p, bool *positional)
{
    if (!need(p, '('))
        return (nmf_ast_arguments_t){0};
    if (p->lex.kind == ')') {
        fail(p, "An instance without arguments is written without parentheses");
        return (nmf_ast_arguments_t){0};
    }
    nmf_ast_arguments_t list = arguments(p, 0, COMPONENT_ARGS);
    bool native = positional && list.count && !list.items[0].key;
    for (size_t i = 0; i < list.count && !p->failed; i++) {
        const nmf_ast_argument_t *a = list.items + i;
        if (!native && !a->key)
            fail_at(p, a->value->span, "Block arguments are written 'name: value'");
        else if (native && a->key)
            fail_at(p, a->key->span, "Cannot mix named arguments and native inputs");
        else if (native && i >= 2)
            fail_at(p, a->value->span, "A compact node takes at most two inputs");
    }
    need(p, ')');
    if (positional)
        *positional = native;
    return list;
}

/* The seven slot words: in and out declare pulses, the others parameters. */
static bool slot_kind(const parser_t *p, nmf_port_kind_t *lane, bool *pulse)
{
    static const struct {
        const char *word;
        nmf_port_kind_t lane;
        bool pulse;
    } words[] = {
        {"in", NMF_PORT_IN, true},           {"out", NMF_PORT_OUT, true},
        {"pin", NMF_PORT_IN, false},         {"pout", NMF_PORT_OUT, false},
        {"local", NMF_PORT_LOCAL, false},    {"setting", NMF_PORT_SETTING, false},
        {"target", NMF_PORT_TARGET, false},
    };
    for (size_t i = 0; i < sizeof(words) / sizeof(*words); i++)
        if (at_word(p, words[i].word)) {
            *lane = words[i].lane;
            *pulse = words[i].pulse;
            return true;
        }
    return false;
}

/* (Type, Type) -> Type: the types of a function of an operation, its inputs
 * (at most two) and its result. */
static nmf_ast_function_t function(parser_t *p)
{
    nmf_ast_function_t f = {0};
    size_t begin = p->lex.span.begin;
    need(p, '(');
    while (!p->failed && p->lex.kind != ')') {
        if (f.input_count == 2) {
            fail(p, "A function has at most two inputs");
            break;
        }
        if (!qualified_type(p, &f.inputs[f.input_count++]) || !take(p, ','))
            break;
    }
    need(p, ')');
    arrow(p);
    qualified_type(p, &f.result);
    f.span = span_from(p, begin);
    return f;
}

static bool signed_link_delay(const nmf_ast_value_t *v)
{
    return v && ((v->kind == NMF_VALUE_SIGNED && v->as.signed_integer >= INT16_MIN) ||
                 (v->kind == NMF_VALUE_UNSIGNED && v->as.unsigned_integer <= INT16_MAX));
}

/* from -> to; after `link`, or name = from -> to followed by two delays. */
static nmf_ast_expr_t *saved_endpoint(parser_t *p)
{
    if (!at_word(p, "anchor"))
        return selector(p, 0);
    nmf_lexer_t next = p->lex;
    nmf_lexer_next(&next);
    if (next.kind != '(')
        return selector(p, 0);
    advance(p);
    need(p, '(');
    nmf_ast_name_t root;
    if (!structural_name(p, &root))
        return NULL;
    nmf_ast_expr_t *e = path(p, 0, root, NULL, true);
    if (!e || !need(p, ')'))
        return NULL;
    if (!e->as.path.count)
        fail_at(p, e->span, "Expected a root and a saved endpoint");
    for (size_t i = 0; i < e->as.path.count; ++i) {
        nmf_postfix_kind_t k = e->as.path.postfix[i].kind;
        if (k != NMF_POSTFIX_MEMBER && !(k == NMF_POSTFIX_PORT && i + 1 == e->as.path.count))
            fail_at(p, e->span, "Expected a saved endpoint path");
    }
    e->saved_anchor = true;
    return e;
}

static void saved_connection(parser_t *p, nmf_ast_item_t *item)
{
    item->kind = NMF_ITEM_CONNECT;
    nmf_lexer_t ahead = p->lex;
    nmf_lexer_next(&ahead);
    const bool named = item->as.connect.file_id || ahead.kind == '=';
    if (named && (!structural_name(p, &item->as.connect.name) || !need(p, '=')))
        return;
    item->as.connect.from = saved_endpoint(p);
    arrow(p);
    item->as.connect.to = saved_endpoint(p);
    if (named && !p->failed) {
        const size_t begin = p->lex.span.begin;
        if (!need(p, '{'))
            return;
        nmf_ast_value_t *delays = record_value(p, 0, begin);
        if (!delays)
            return;
        const nmf_ast_value_t *current = nmf_ast_record_field(delays, "current_delay");
        const nmf_ast_value_t *initial = nmf_ast_record_field(delays, "initial_delay");
        /* `loops: true` says the link closes a loop on purpose. */
        const nmf_ast_value_t *loops = nmf_ast_record_field(delays, "loops");
        if (delays->as.record.count != 2u + !!loops || !current || !initial) {
            fail_at(p, delays->span, "A named link needs current_delay and initial_delay");
            return;
        }
        if (loops && (loops->kind != NMF_VALUE_BOOL || !loops->as.boolean)) {
            fail_at(p, loops->span, "A link marks a loop with loops: true");
            return;
        }
        const nmf_ast_value_t *invalid = !signed_link_delay(current) ? current
                                       : !signed_link_delay(initial) ? initial : NULL;
        if (invalid) {
            fail_at(p, invalid->span, "A link delay must be a signed 16-bit integer");
            return;
        }
        item->as.connect.delays = delays;
    }
    need(p, ';');
}

/* name: Op(Type, Type) -> Type, a parameter operation and the types of its
 * function; the caller takes what follows. */
static void operation_bindings(parser_t *p, nmf_ast_item_t *item)
{
    advance(p);
    if (!need(p, '{'))
        return;
    struct { nmf_ast_item_t **items; size_t count, capacity; } list = {0};
    do {
        nmf_ast_item_t *port = allocate(p, sizeof(*port));
        if (!port)
            return;
        size_t begin = p->lex.span.begin;
        port->kind = NMF_ITEM_PORT;
        port->origin = p->source;
        bool input = word(p, "pin");
        if ((!input && !need_word(p, "pout")) || !need(p, '['))
            return;
        port->as.port.lane = input ? NMF_PORT_IN : NMF_PORT_OUT;
        port->as.port.override_index = selector(p, 0);
        if (!slot_index(port->as.port.override_index)) {
            fail(p, "Expected a static operation slot index or label");
            return;
        }
        if (!need(p, ']') || !need_word(p, input ? "from" : "writes"))
            return;
        nmf_ast_expr_t *e = selector(p, 0);
        validate_actual(p, e, input ? NMF_ARG_FROM : NMF_ARG_WRITES);
        if (input && e)
            e->mode = NMF_ARG_FROM;
        if (input)
            port->as.port.value = e;
        else
            port->as.port.destination = e;
        need(p, ';');
        port->span = span_from(p, begin);
        PUSH(p, list, port);
    } while (!p->failed && p->lex.kind != '}');
    need(p, '}');
    item->as.operation.bindings = (nmf_ast_items_t){list.items, list.count};
}

static void operation_item(parser_t *p, nmf_ast_item_t *item)
{
    item->kind = NMF_ITEM_OPERATION;
    if (!structural_name(p, &item->as.operation.name))
        return;
    if (p->lex.kind == '{') {
        fail(p, "A source operation can only be declared at file top level");
        return;
    }
    need(p, ':');
    if (!p->failed)
        qualified_type(p, &item->as.operation.operation);
    if (!p->failed)
        item->as.operation.function = function(p);
}

static void wire_item(parser_t *p, nmf_ast_item_t *item)
{
    item->kind = NMF_ITEM_WIRE;
    structural_name(p, &item->as.wire.name);
    need(p, ':');
    qualified_type(p, &item->as.wire.type);
    need(p, '=');
    item->as.wire.value = selector(p, 0);
    need(p, ';');
}

static bool explicit_lane(const nmf_ast_expr_t *e)
{
    return e->kind == NMF_EXPR_PATH && e->as.path.count &&
           e->as.path.postfix[e->as.path.count - 1].kind == NMF_POSTFIX_PORT;
}

/* A stray call used to be the spelling of a named handler. Pin the
 * diagnostic to the opening parenthesis, including across comments. */
static nmf_span_t event_error_span(const parser_t *p, const nmf_ast_expr_t *e)
{
    if (!nmf_ast_callee(e).data || e->as.path.base)
        return e->span;
    nmf_lexer_t call = p->lex;
    call.cursor = e->as.path.name.span.end;
    nmf_lexer_next(&call);
    return call.span;
}

static void flow_endpoint(parser_t *p, nmf_ast_expr_t *e, const char *lane)
{
    if (p->failed)
        return;
    if (explicit_lane(e) && !pulse_path(e, lane)) {
        fail_at(p, e->span, "Expected a pulse %s endpoint. Use named arguments for data", lane);
        return;
    }
    if (e->grouping || !pulse_path(e, lane)) {
        fail_at(p, event_error_span(p, e), "Expected a structural pulse endpoint, not an expression or event");
        return;
    }
    /* Standalone event words here are ordinary structural names. Do not
     * quote the head of a generator path such as frame[0].outlet. */
    if (e->kind == NMF_EXPR_PATH && !e->as.path.count) {
        nmf_text_t n = e->as.path.name.text;
        if (nmf_text_is(n, "frame") || nmf_text_is(n, "any") || nmf_text_is(n, "all") ||
            nmf_text_is(n, "message") || nmf_text_is(n, "rise") || nmf_text_is(n, "fall") ||
            nmf_text_is(n, "change")) {
            nmf_ast_value_t *v = new_value(p, NMF_VALUE_STRING, e->span.begin);
            if (v) {
                v->span = e->span;
                v->as.text = n;
                e->kind = NMF_EXPR_VALUE;
                e->as.value = v;
            }
        }
    }
}

static bool same_endpoint(const nmf_ast_expr_t *a, const nmf_ast_expr_t *b)
{
    nmf_text_t x, y;
    if (nmf_ast_endpoint_name(a, &x) && nmf_ast_endpoint_name(b, &y))
        return nmf_text_equal(x, y);
    return nmf_ast_expr_equal(a, b);
}

static nmf_ast_expr_t *flow_ends(parser_t *p, const char *lane)
{
    if (p->lex.kind == '(') {
        fail(p, "Expected a pulse name or an endpoint list");
        return NULL;
    }
    nmf_ast_expr_t *e = selector(p, 0);
    if (p->failed || !e)
        return NULL;
    if (e->kind != NMF_EXPR_LIST || e->grouping)
        flow_endpoint(p, e, lane);
    else {
        if (e->as.list.count < 2)
            fail_at(p, e->span, "An endpoint list needs at least two distinct endpoints");
        for (size_t i = 0; i < e->as.list.count && !p->failed; ++i) {
            nmf_ast_expr_t *v = e->as.list.items[i];
            flow_endpoint(p, v, lane);
            for (size_t j = 0; !p->failed && j < i; ++j)
                if (same_endpoint(e->as.list.items[j], v))
                    fail_at(p, v->span, "Duplicate endpoint in pulse list");
        }
    }
    return e;
}

static nmf_ast_route_t flow_path(parser_t *p)
{
    size_t begin = p->lex.span.begin;
    struct {
        nmf_ast_expr_t **items;
        size_t count, capacity;
    } steps = {0};
    do {
        if (p->lex.kind == '{') {
            fail(p, "A choice table cannot follow an intermediate endpoint");
            break;
        }
        nmf_ast_expr_t *step = flow_ends(p, "in");
        if (p->failed || !step)
            break;
        if (at_arrow(p) && (step->kind == NMF_EXPR_LIST || explicit_lane(step)))
            fail_at(p, step->span, "An intermediate path step must name a single child");
        PUSH(p, steps, step);
    } while (!p->failed && at_arrow(p) && arrow(p));
    return (nmf_ast_route_t){steps.items, steps.count, span_from(p, begin)};
}

static void edge_keys(parser_t *p, const nmf_ast_expr_t *e)
{
    if (!e || !nmf_text_is(nmf_ast_callee(e), "edge") || e->as.path.count != 1) {
        fail(p, "Expected an edge selector");
        return;
    }
    nmf_ast_arguments_t args = e->as.path.postfix[0].as.call;
    bool initial = false, current = false;
    bool file_id = false;
    if (args.count < 2)
        fail_at(p, e->span, "Expected two pulse endpoints in edge");
    for (size_t i = 0; i < args.count; i++) {
        const nmf_ast_expr_t *key = args.items[i].key;
        if (i < 2 && !key) {
            flow_endpoint(p, args.items[i].value, i ? "in" : "out");
            continue;
        }
        if (!key || i < 2) {
            fail_at(p, args.items[i].value->span, "edge needs two endpoints followed by named delays");
            return;
        }
        nmf_text_t name = key->as.path.name.text;
        bool *seen = nmf_text_is(name, "initial_delay") ? &initial :
                     nmf_text_is(name, "current_delay") ? &current :
                     nmf_text_is(name, "file_id") ? &file_id : NULL;
        if (!seen || *seen) {
            fail_at(p, key->span, "Unknown or repeated edge assertion");
            return;
        }
        *seen = true;
        nmf_ast_expr_t *x = args.items[i].value;
        if (x->kind != NMF_EXPR_VALUE || x->grouping ||
            (seen == &file_id ? x->as.value->kind != NMF_VALUE_UNSIGNED ||
                                !x->as.value->as.unsigned_integer || x->as.value->as.unsigned_integer > UINT32_MAX
                              : !signed_link_delay(x->as.value)))
            fail_at(p, x->span, "Expected a positive file ID or signed 16-bit delay");
    }
}

static void flow_item(parser_t *p, nmf_ast_item_t *item)
{
    item->kind = NMF_ITEM_FLOW;
    nmf_ast_expr_t *from = flow_ends(p, "out");
    if (p->failed || !from)
        return;
    item->as.flow.source = from;
    if (!arrow(p))
        return;
    if (p->lex.kind != '{') {
        item->as.flow.path = flow_path(p);
        if (p->failed)
            return;
        if ((at_word(p, "loops") || at_word(p, "delay") || at_word(p, "as")) &&
            (from->kind == NMF_EXPR_LIST || item->as.flow.path.count != 1 ||
             item->as.flow.path.steps[0]->kind == NMF_EXPR_LIST)) {
            fail(p, "A delay, loops or path name requires a single arrow between two endpoints");
            return;
        }
        if (at_word(p, "delay")) {
            advance(p);
            if (!need_word(p, "visits") || !need(p, '('))
                return;
            if (p->lex.kind != NMF_TOKEN_INTEGER) {
                fail(p, "Expected a positive visit count");
                return;
            }
            nmf_ast_value_t *n = integer_value(p, false, p->lex.span.begin, false);
            if (!n)
                return;
            if (!n->as.unsigned_integer || n->as.unsigned_integer > INT16_MAX)
                fail_at(p, n->span, "Expected 1 to 32767 graph visits");
            item->as.flow.visits = n;
            need(p, ')');
        }
        item->as.flow.loops = word(p, "loops");
        if (at_word(p, "as")) {
            advance(p);
            structural_name(p, &item->as.flow.name);
        }
        need(p, ';');
        return;
    }
    if (from->kind == NMF_EXPR_LIST || explicit_lane(from)) {
        fail(p, "A choice table starts at a single switch name");
        return;
    }
    advance(p);
    struct {
        nmf_ast_choice_t *items;
        size_t count, capacity;
    } choices = {0};
    do {
        nmf_ast_choice_t arm = {0};
        size_t begin = p->lex.span.begin;
        if (choices.count && word(p, "default"))
            arm.otherwise = true;
        else {
            if (!need_word(p, "case"))
                return;
            begin = p->lex.span.begin;
            bool negative = take(p, '-');
            uint64_t n;
            if (!integer(p, &n))
                return;
            if (n > (uint64_t)INT32_MAX + negative) {
                fail_at(p, span_from(p, begin), "Choice label is outside the int32 range");
                return;
            }
            arm.label = negative ? (int32_t)-(int64_t)n : (int32_t)n;
            for (size_t j = 0; j < choices.count; ++j)
                if (choices.items[j].label == arm.label) {
                    fail_at(p, span_from(p, begin), "Duplicate case label in choice table");
                    return;
                }
        }
        arm.label_span = span_from(p, begin);
        if (!arrow(p))
            return;
        if (at_word(p, "_")) {
            arm.path.span = p->lex.span;
            advance(p);
        } else
            arm.path = flow_path(p);
        if (!need(p, ';'))
            return;
        PUSH(p, choices, arm);
        if (arm.otherwise)
            break;
        if (p->lex.kind == '}') {
            fail(p, "A choice table needs a final default arm");
            return;
        }
    } while (!p->failed);
    need(p, '}');
    item->as.flow.choices = choices.items;
    item->as.flow.count = choices.count;
}

/* The ledger stores single, resolved edges in physical order. Do not run
 * the author-level fan-out expansion a second time when reopening it. */
static void physical_route(parser_t *p, nmf_ast_item_t *item)
{
    if (word(p, "data")) {
        saved_connection(p, item);
        /* One end may be a position found from the region's root: the
         * route reads it or writes it, and the other end is a slot here. */
        nmf_ast_expr_t *from = item->as.connect.from, *to = item->as.connect.to;
        if (p->failed || !from || !to)
            return;
        if (from->saved_anchor && to->saved_anchor) {
            fail_at(p, to->span, "A saved data route has a slot of its graph at one end");
            return;
        }
        nmf_ast_expr_t *position = from->saved_anchor ? from : to->saved_anchor ? to : NULL;
        if (position) {
            position->as.path.rooted = true;
            item->as.connect.remote_from = position == from;
            item->as.connect.remote_to = position == to;
        }
        return;
    }
    if (!need_word(p, "pulse"))
        return;
    nmf_ast_item_t route = {0};
    flow_item(p, &route);
    if (p->failed)
        return;
    if (route.as.flow.count || route.as.flow.path.count != 1 ||
        route.as.flow.source->kind == NMF_EXPR_LIST || route.as.flow.path.steps[0]->kind == NMF_EXPR_LIST) {
        fail(p, "A saved route must resolve to one physical edge");
        return;
    }
    item->kind = NMF_ITEM_CONNECT;
    item->as.connect.pulse = true;
    item->as.connect.from = route.as.flow.source;
    item->as.connect.to = route.as.flow.path.steps[0];
    item->as.connect.name = route.as.flow.name;
    item->as.connect.loops = route.as.flow.loops;
    if (route.as.flow.visits)
        item->as.connect.visits = (int16_t)route.as.flow.visits->as.unsigned_integer;
}

static void activation(parser_t *p, nmf_ast_item_t *item)
{
    item->kind = NMF_ITEM_ACTIVATION;
    advance(p);
    item->as.flow.source = expression(p, 0, NMF_PREC_UNARY);
    flow_endpoint(p, item->as.flow.source, "out");
    if (!need(p, ':'))
        return;
    size_t begin = p->lex.span.begin;
    struct { nmf_ast_expr_t **items; size_t count, capacity; } targets = {0};
    do {
        nmf_ast_expr_t *to = expression(p, 0, NMF_PREC_UNARY);
        flow_endpoint(p, to, "in");
        if (p->failed)
            return;
        PUSH(p, targets, to);
    } while (take(p, '<'));
    if (targets.count < 2)
        fail(p, "Expected at least two activation targets separated by '<'");
    item->as.flow.path = (nmf_ast_route_t){targets.items, targets.count, span_from(p, begin)};
    need(p, ';');
}

static void handler_item(parser_t *p, nmf_ast_item_t *item)
{
    item->kind = NMF_ITEM_HANDLER;
    if (p->lex.kind == '(') {
        fail(p, "Expected an event after 'on'");
        return;
    }
    p->receiver = true;
    nmf_ast_expr_t *event = selector(p, 0);
    p->receiver = false;
    if (p->failed)
        return;
    if (!event_shape(p, event)) {
        fail_at(p, event_error_span(p, event), "Expected a pulse or event after 'on'");
        return;
    }
    item->as.handler.event = event;
    if (p->lex.kind == '(') {
        p->extensions = true;
        if (!payload_endpoint(event, "out")) {
            fail_at(p, event->span, "A payload binding needs a single pulse endpoint");
            return;
        }
        advance(p);
        if (!need_word(p, "let") ||
            !value_binding(p, &item->as.handler.payload, &item->as.handler.unpack) || !need(p, ')'))
            return;
    }
    if (word(p, "as") && !structural_name(p, &item->as.handler.name))
        return;
    item->as.handler.body = block(p, 0);
}

/* Named fields in the fixed schemas accept the same quoted spelling as
 * named call arguments. The field value itself must be a pulse/state name. */
static bool schema_key(parser_t *p, const char *first, const char *second, bool *is_first)
{
    nmf_ast_name_t key = {0};
    if (p->lex.kind == NMF_TOKEN_IDENTIFIER)
        key = word_name(p);
    else if (!string(p, &key))
        return false;
    *is_first = nmf_text_is(key.text, first);
    if (!*is_first && (!second || !nmf_text_is(key.text, second))) {
        if (second)
            fail_at(p, key.span, "Expected fields %s and %s", first, second);
        else
            fail_at(p, key.span, "Expected field '%s'", first);
        return false;
    }
    return need(p, ':');
}

static void lifecycle_fields(parser_t *p, nmf_ast_item_t *item)
{
    bool start = false, stop = false;
    need(p, '(');
    while (!p->failed && p->lex.kind != ')') {
        bool is_start;
        nmf_span_t key = p->lex.span;
        if (!schema_key(p, "start", "stop", &is_start))
            return;
        if (is_start ? start : stop) {
            fail_at(p, key, "Duplicate lifecycle field %s", is_start ? "start" : "stop");
            return;
        }
        structural_name(p, is_start ? &item->as.lifecycle.start : &item->as.lifecycle.stop);
        *(is_start ? &start : &stop) = true;
        if (!take(p, ','))
            break;
    }
    need(p, ')');
    if (!p->failed && (!start || !stop))
        fail(p, "A lifecycle names both start and stop");
    need(p, ';');
}

static bool definition_in_place(parser_t *p, nmf_ast_root_t *out, unsigned depth);
static bool item_attributes(parser_t *p, nmf_ast_item_t *item, bool node);
static bool identity_attribute(parser_t *p, nmf_ast_item_t *item);
static bool port_attributes(parser_t *p, bool *saved_active, bool *disabled,
                            nmf_ast_name_t *raw_name, const nmf_ast_item_attributes_t **spelling);
static bool saved_port(parser_t *p, nmf_ast_item_t *item, bool saved_active, bool disabled);
static bool saved_behavior_state(parser_t *p, const nmf_ast_value_t *state);

/* Whether the token after the current one is the word `text`. */
#include "dependencies_parse.inc"

/* Find the declaration before validating its attributes. Malformed lists
 * are left to the attribute parser. */
typedef enum item_annotation {
    ANNOTATION_DEFINITION, ANNOTATION_NODE, ANNOTATION_GRAPH, ANNOTATION_PORT, ANNOTATION_LINK, ANNOTATION_OTHER
} item_annotation_t;

static item_annotation_t item_annotation(const parser_t *p, nmf_span_t *span)
{
    nmf_lexer_t ahead = p->lex;
    span->begin = ahead.span.begin;
    do {
        nmf_lexer_next(&ahead);
        if (ahead.kind != '[')
            return ANNOTATION_DEFINITION;
        size_t depth = 1;
        do {
            nmf_lexer_next(&ahead);
            if (ahead.error || ahead.kind == NMF_TOKEN_END)
                return ANNOTATION_DEFINITION;
            if (ahead.kind == '[')
                depth++;
            else if (ahead.kind == ']')
                depth--;
        } while (depth);
        span->end = ahead.span.end;
        nmf_lexer_next(&ahead);
    } while (ahead.kind == '@');
    if (nmf_lexer_is(&ahead, "export"))
        nmf_lexer_next(&ahead);
    if (nmf_lexer_is(&ahead, "node"))
        return ANNOTATION_NODE;
    if (nmf_lexer_is(&ahead, "graph"))
        return ANNOTATION_GRAPH;
    if (p->identified && nmf_lexer_is(&ahead, "link"))
        return ANNOTATION_LINK;
    if (nmf_lexer_is(&ahead, "in") || nmf_lexer_is(&ahead, "out") || nmf_lexer_is(&ahead, "pin") ||
        nmf_lexer_is(&ahead, "target"))
        return ANNOTATION_PORT;
    /* A region's stored source gives a stored slot its saved name. */
    if (p->tree->physical_routes && (nmf_lexer_is(&ahead, "local") || nmf_lexer_is(&ahead, "setting")))
        return ANNOTATION_PORT;
    if (nmf_lexer_is(&ahead, "extern")) {
        nmf_lexer_next(&ahead);
        if (nmf_lexer_is(&ahead, "type") || nmf_lexer_is(&ahead, "operation"))
            return ANNOTATION_DEFINITION;
    }
    return nmf_lexer_is(&ahead, "block") ? ANNOTATION_DEFINITION : ANNOTATION_OTHER;
}

/* A list that declares only slots, as `what` says. */
static void slots_only(parser_t *p, nmf_ast_items_t items, const char *what)
{
    for (size_t i = 0; !p->failed && i < items.count; i++)
        if (items.data[i]->kind != NMF_ITEM_PORT)
            fail_at(p, items.data[i]->span,
                    "%s only slots: in, out, pin, pout, local, setting and target", what);
}

static void output_binding(parser_t *p, nmf_ast_name_t *alias, nmf_ast_expr_t **dest)
{
    if (alias && word(p, "as"))
        structural_name(p, alias);
    if (word(p, "writes")) {
        *dest = selector(p, 0);
        validate_actual(p, *dest, NMF_ARG_WRITES);
    }
    if (at_arrow(p))
        fail(p, "Use 'writes' to publish an output");
}

/* A slot declaration, or just the value of a data slot in a with body. */
static bool slot(parser_t *p, nmf_ast_item_t *item, nmf_port_kind_t lane, bool pulse, bool with_values,
                 bool in_with)
{
    advance(p);
    item->kind = NMF_ITEM_PORT;
    item->as.port.lane = lane;
    item->as.port.pulse = pulse;
    if (with_values && take(p, '[')) {
        if (item->as.port.added) {
            fail(p, "An added slot takes a name, not an index");
            return false;
        }
        item->as.port.override_index = selector(p, 0);
        need(p, ']');
    } else if (with_values && item->as.port.added && take(p, '(')) {
        item->as.port.added_name = selector(p, 0);
        need(p, ')');
    } else {
        /* A quoted label may be empty; an identifier may not. */
        bool have = p->lex.kind == NMF_TOKEN_STRING ? string(p, &item->as.port.name)
                                                     : structural_name(p, &item->as.port.name);
        if (have && has_nul(item->as.port.name.text))
            fail_at(p, item->as.port.name.span, "A port name cannot contain NUL");
    }
    if (pulse && !with_values && !p->node_slots && !p->external && p->lex.kind == ':') {
        p->extensions = true;
        advance(p);
        value_type(p, &item->as.port.type);
    }
    if (!pulse) {
        bool typed = with_values ? take(p, ':') : need(p, ':');
        if (typed && in_with && lane == NMF_PORT_IN && at_word(p, "none")) {
            /* A pin saved with no type, such as a one-operand Op's second. */
            item->as.port.type.name = (nmf_ast_name_t){.text = {"None", 4}, .span = p->lex.span};
            item->as.port.typeless = true;
            advance(p);
            if (p->lex.kind != ';') {
                fail(p, "A pin of no type holds no value");
                return false;
            }
        } else if (typed)
            qualified_type(p, &item->as.port.type);
        if (take(p, '=')) {
            nmf_lexer_t brace = p->lex;
            if (brace.kind == '{')
                nmf_lexer_next(&brace);
            item->as.port.value =
                (p->lex.kind == '{' && !record_has_with(brace)) ? record_literal(p) : selector(p, 0);
        }
        else if (at_word(p, "from") && (lane == NMF_PORT_IN || lane == NMF_PORT_TARGET)) {
            advance(p);
            item->as.port.value = selector(p, 0);
            validate_actual(p, item->as.port.value, NMF_ARG_FROM);
            if (item->as.port.value)
                item->as.port.value->mode = NMF_ARG_FROM;
        }
        if (lane == NMF_PORT_OUT)
            output_binding(p, with_values ? &item->as.port.alias : NULL, &item->as.port.destination);
        if (with_values && !typed && !item->as.port.label.text.data && !item->as.port.value &&
            !item->as.port.alias.text.data && !item->as.port.destination)
            fail(p, "A slot override needs a type, value, output binding or saved name");
    }
    if (pulse && in_with && word(p, "as")) {
        if (item->as.port.label.text.data) {
            fail_at(p, item->as.port.label.span, "A pulse cannot combine a source alias with raw_name");
            return false;
        }
        if (!structural_name(p, &item->as.port.source_name))
            return false;
    }
    /* An extern block's slot may be one a setting adds. */
    if (p->external && !with_values && at_word(p, "when")) {
        advance(p);
        bool have = structural_name(p, &item->as.port.when);
        if (have && take(p, NMF_TOKEN_GREATER_EQUAL) && integer(p, &item->as.port.when_at_least) &&
            !item->as.port.when_at_least)
            fail_at(p, item->as.port.when.span, "A slot a count adds needs a count of at least 1");
    }
    return need(p, ';');
}

static nmf_ast_items_t node_overrides(parser_t *p)
{
    struct {
        nmf_ast_item_t **items;
        size_t count, capacity;
    } list = {0};
    if (!need(p, '{'))
        return (nmf_ast_items_t){0};
    while (!p->failed && p->lex.kind != '}') {
        nmf_port_kind_t lane;
        bool pulse, saved_active = false, disabled = false;
        nmf_ast_name_t raw_name = {0};
        size_t begin = p->lex.span.begin;
        const nmf_ast_item_attributes_t *spelling = NULL;
        if (p->lex.kind != '@' && word(p, "generate")) {
            nmf_ast_item_t *gen = allocate(p, sizeof(*gen));
            if (!gen)
                break;
            gen->kind = NMF_ITEM_GENERATE;
            identifier(p, &gen->as.generate.name);
            need_word(p, "for");
            identifier(p, &gen->as.generate.variable);
            need_word(p, "in");
            gen->as.generate.range = range(p);
            gen->as.generate.items = node_overrides(p);
            gen->span = span_from(p, begin);
            gen->origin = p->source;
            PUSH(p, list, gen);
            continue;
        }
        if (p->lex.kind == '@' && !port_attributes(p, &saved_active, &disabled, &raw_name, &spelling))
            break;
        /* `without pin NAME;` names a slot of its block the node lacks,
         * `without out NAME;` a pulse; `without target;` says it has no
         * target and works on its script's owner. `add` adds a dynamic slot
         * after the block's own. */
        bool exported = word(p, "export");
        if (exported && (!p->flat || !at_word(p, "pout"))) {
            fail(p, "Only a node output in an inline block can be exported");
            break;
        }
        bool without = word(p, "without");
        bool added = !without && word(p, "add");
        if (!slot_kind(p, &lane, &pulse)) {
            fail_at(p, (nmf_span_t){begin, p->lex.span.end},
                    "with gives a node's slots: in, out, pin, pout, local, setting and target");
            break;
        }
        if (without && (saved_active || disabled || raw_name.text.data)) {
            fail_at(p, (nmf_span_t){begin, p->lex.span.end}, "A slot the node lacks has no saved state");
            break;
        }
        if (added && lane == NMF_PORT_TARGET) {
            fail_at(p, (nmf_span_t){begin, p->lex.span.end},
                    "A node has at most one target; target cannot be added");
            break;
        }
        if (without) {
            nmf_ast_item_t *entry = allocate(p, sizeof(*entry));
            if (!entry)
                break;
            entry->kind = NMF_ITEM_PORT;
            entry->as.port.lane = lane;
            entry->as.port.pulse = pulse;
            entry->as.port.absent = true;
            advance(p);
            if (lane != NMF_PORT_TARGET) {
                bool have = p->lex.kind == NMF_TOKEN_STRING ? string(p, &entry->as.port.name)
                                                            : structural_name(p, &entry->as.port.name);
                if (!have)
                    break;
                if (has_nul(entry->as.port.name.text)) {
                    fail_at(p, entry->as.port.name.span, "A port name cannot contain NUL");
                    break;
                }
            }
            if (!need(p, ';'))
                break;
            entry->span = span_from(p, begin);
            entry->origin = p->source;
            PUSH(p, list, entry);
            continue;
        }
        nmf_ast_item_t *entry = allocate(p, sizeof(*entry));
        if (!entry)
            break;
        entry->exported = exported;
        entry->as.port.added = added;
        entry->as.port.spelling = spelling;
        entry->as.port.label = raw_name;
        if (!slot(p, entry, lane, pulse, !pulse, true))
            break;
        if (exported && !entry->as.port.alias.text.data)
            fail_at(p, span_from(p, begin), "An exported output requires an alias");
        if (!added && pulse && !saved_active && !raw_name.text.data && !entry->as.port.source_name.text.data) {
            fail_at(p, (nmf_span_t){begin, p->lex.span.end},
                    "Write 'add %s ...;' to add a pulse or use 'as' to name an existing pulse",
                    lane == NMF_PORT_OUT ? "out" : "in");
            break;
        }
        entry->span = span_from(p, begin);
        if (!saved_port(p, entry, saved_active, disabled))
            break;
        entry->origin = p->source;
        PUSH(p, list, entry);
    }
    need(p, '}');
    return (nmf_ast_items_t){list.items, list.count};
}

/* An order names either a local dispatch or Machine.State.dispatch. */
static nmf_ast_qualified_name_t dispatch_name(parser_t *p)
{
    nmf_ast_name_t parts[3];
    size_t count = 0;
    do {
        if (count == 3) {
            fail(p, "An order names a handler or timer, optionally as Machine.State.name");
            return (nmf_ast_qualified_name_t){0};
        }
        if (!structural_name(p, &parts[count++]))
            return (nmf_ast_qualified_name_t){0};
    } while (take(p, '.'));
    if (count == 2) {
        fail_at(p, parts[1].span, "An order names a handler or timer as name or Machine.State.name");
        return (nmf_ast_qualified_name_t){0};
    }
    nmf_ast_name_t *segments = allocate(p, count * sizeof(*segments));
    if (segments)
        memcpy(segments, parts, count * sizeof(*segments));
    return (nmf_ast_qualified_name_t){segments, count};
}

static void order_fields(parser_t *p, nmf_ast_item_t *item)
{
    item->kind = NMF_ITEM_ORDER;
    item->as.order.before = dispatch_name(p);
    need(p, '<');
    item->as.order.after = dispatch_name(p);
    need(p, ';');
}

static void timer_fields(parser_t *p, nmf_ast_item_t *item)
{
    item->kind = NMF_ITEM_TIMER;
    structural_name(p, &item->as.timer.name);
    if (take(p, '(')) {
        struct {
            nmf_ast_column_t *items;
            size_t count, capacity;
        } list = {0};
        while (!p->failed && p->lex.kind != ')') {
            nmf_ast_column_t parameter = {0};
            identifier(p, &parameter.name);
            need(p, ':');
            single_type(p, &parameter.type);
            PUSH(p, list, parameter);
            if (!take(p, ','))
                break;
        }
        need(p, ')');
        item->as.timer.parameters = list.items;
        item->as.timer.parameter_count = list.count;
    }
    need(p, ':');
    if (identifier(p, &item->as.timer.clock)) {
        nmf_text_t clock = item->as.timer.clock.text;
        if (!nmf_text_is(clock, "time") && !nmf_text_is(clock, "wall") &&
            !nmf_text_is(clock, "frames"))
            fail_at(p, item->as.timer.clock.span, "A timer clock is frames, time or wall");
    }
    item->as.timer.body = block(p, 0);
}

static void register_fields(parser_t *p, nmf_ast_item_t *item)
{
    item->kind = NMF_ITEM_REG;
    structural_name(p, &item->as.variable.name);
    need(p, ':');
    single_type(p, &item->as.variable.type);
    if (take(p, '='))
        item->as.variable.value = selector(p, 0);
    need(p, ';');
}

static void exposure(parser_t *p, nmf_ast_item_t *item)
{
    item->kind = NMF_ITEM_EXPOSE;
    item->as.expose.parameter = selector(p, 0);
    need_word(p, "as");
    item->as.expose.output = word(p, "pout");
    if (!item->as.expose.output)
        need_word(p, "pin");
    structural_name(p, &item->as.expose.name);
    if (at_word(p, item->as.expose.output ? "writes" : "from")) {
        advance(p);
        item->as.expose.binding = selector(p, 0);
        validate_actual(p, item->as.expose.binding, item->as.expose.output ? NMF_ARG_WRITES : NMF_ARG_FROM);
    }
    need(p, ';');
}

typedef enum { BODY_GRAPH, BODY_FSM, BODY_STATE } body_kind_t;

static nmf_ast_items_t items(parser_t *p, unsigned depth, body_kind_t body);

static void machine_fields(parser_t *p, nmf_ast_item_t *item, unsigned depth)
{
    item->kind = NMF_ITEM_FSM;
    structural_name(p, &item->as.fsm.name);
    need(p, '(');
    bool initial;
    if (schema_key(p, "initial", NULL, &initial))
        structural_name(p, &item->as.fsm.initial);
    take(p, ',');
    need(p, ')');
    item->as.fsm.items = items(p, depth + 1, BODY_FSM);
}

/* Context words such as timer and state can name structural endpoints.
 * A member access or arrow cannot begin a declaration of that kind. */
static bool route_head(const parser_t *p)
{
    if (p->lex.kind != NMF_TOKEN_IDENTIFIER)
        return false;
    nmf_lexer_t next = p->lex;
    nmf_lexer_next(&next);
    return next.kind == '.' || next.kind == '-';
}

static nmf_ast_items_t items(parser_t *p, unsigned depth, body_kind_t body)
{
    struct {
        nmf_ast_item_t **items;
        size_t count, capacity;
    } list = {0};
    if (depth > BLOCK_DEPTH) {
        fail(p, "Graphs are nested too deeply");
        return (nmf_ast_items_t){0};
    }
    if (!need(p, '{'))
        return (nmf_ast_items_t){0};
    while (!p->failed && p->lex.kind != '}') {
        size_t begin = p->lex.span.begin;
        nmf_ast_item_t item = {0};
        nmf_port_kind_t lane;
        bool pulse, saved_active = false, disabled = false;
        /* A region's stored source declares a member of an instance by its
         * key and gives the name it is saved under beside it. */
        nmf_ast_name_t saved_name = {0};
        if (p->lex.kind == '@') {
            nmf_span_t annotation;
            item_annotation_t kind = item_annotation(p, &annotation);
            if (kind == ANNOTATION_OTHER) {
                fail_at(p, annotation, "Attributes on items are not supported; only block, "
                                       "type or operation declarations can have them here");
                break;
            }
            if ((kind == ANNOTATION_NODE || kind == ANNOTATION_GRAPH) &&
                !item_attributes(p, &item, kind == ANNOTATION_NODE))
                break;
            if (kind == ANNOTATION_LINK || (kind == ANNOTATION_PORT && p->identified)) {
                if (!identity_attribute(p, &item))
                    break;
            } else if (kind == ANNOTATION_PORT &&
                       !port_attributes(p, &saved_active, &disabled,
                                        p->tree->physical_routes ? &saved_name : NULL, NULL))
                break;
        }
        bool route = body == BODY_GRAPH && !p->node_slots && !p->external && route_head(p);
        if (body == BODY_FSM && !at_word(p, "state")) {
            fail(p, "A state machine holds states only");
            break;
        }
        if (!route && body != BODY_FSM && at_word(p, "state")) {
            fail(p, "A state belongs inside a state machine");
            break;
        }
        if (!route && body != BODY_STATE && (at_word(p, "enter") || at_word(p, "exit"))) {
            fail(p, "An enter or exit block belongs inside a state");
            break;
        }
        if (!route && word(p, "export")) {
            item.exported = true;
            item.writable = at_word(p, "inout") && next_word(p, "local");
            if (item.writable)
                advance(p);
            bool allowed = p->node_slots ? p->flat && at_word(p, "pout") :
                at_word(p, "local") || at_word(p, "bundle") || at_word(p, "read") ||
                at_word(p, "view") || at_word(p, "write") ||
                at_word(p, "inout") || (p->flat && at_word(p, "node"));
            if (!allowed || body != BODY_GRAPH || p->external) {
                fail(p, "Invalid export in this body");
                break;
            }
        }
        if (route)
            flow_item(p, &item);
        else if (at_word(p, "view") && (next_word(p, "object") || next_word(p, "read"))) {
            if (body != BODY_GRAPH || p->node_slots || p->external) {
                fail(p, "A view belongs in a graph");
                break;
            }
            p->extensions = true;
            advance(p);
            item.kind = NMF_ITEM_VIEW;
            nmf_dependency_t *d = &item.as.binding.declaration;
            if (!dependency(p, d, DEP_LOCAL, false) || !need(p, '='))
                break;
            d->argument = d->kind == NMF_DEP_OBJECT ? value_expr(p, identity_ref(p)) : place(p);
            need(p, ';');
        } else if ((at_word(p, "bundle") ||
            (item.exported && (at_word(p, "read") || at_word(p, "write") || at_word(p, "inout"))))) {
            if (body != BODY_GRAPH || p->node_slots || p->external)
                fail(p, "A binding belongs in a graph");
            else
                binding_item(p, &item);
        } else if (word(p, "inline")) {
            if (body != BODY_GRAPH || p->node_slots || p->external)
                fail(p, "An inline instance belongs in a graph");
            item.kind = NMF_ITEM_NODE;
            item.flat = true;
            structural_name(p, &item.as.node.name);
            need(p, ':');
            item.as.node.type = type_name(p);
            if (p->lex.kind == '<')
                item.as.node.suffix = type_list(p, false, 0);
            if (p->lex.kind == '(') {
                item.as.node.has_arguments = true;
                item.as.node.arguments = type_arguments(p, NULL);
            }
            need(p, ';');
        } else if (word(p, "fsm")) {
            machine_fields(p, &item, depth);
        } else if (word(p, "state")) {
            item.kind = NMF_ITEM_STATE;
            structural_name(p, &item.as.graph.name);
            item.as.graph.items = items(p, depth + 1, BODY_STATE);
        } else if (at_word(p, "enter") || at_word(p, "exit")) {
            item.kind = at_word(p, "enter") ? NMF_ITEM_ENTER : NMF_ITEM_EXIT;
            advance(p);
            item.as.body = block(p, 0);
        } else if (p->lex.kind == '@' || at_word(p, "block") ||
                   (at_word(p, "extern") && (next_word(p, "block") || next_word(p, "type") ||
                                              next_word(p, "operation")))) {
            /* A block, a type or an operation declared in place. */
            nmf_ast_root_t *definition = allocate(p, sizeof(*definition));
            if (!definition || !definition_in_place(p, definition, depth + 1))
                break;
            item.kind = NMF_ITEM_DECLARATION;
            item.as.definition = definition;
        } else if (word(p, "extern")) {
            external(p, &item);
        } else if (word(p, "replace")) {
            item.kind = NMF_ITEM_REPLACE;
            identifier(p, &item.as.replace.old);
            need_word(p, "with");
            identifier(p, &item.as.replace.name);
            item.as.replace.body = block(p, 0);
        } else if (word(p, "reg")) {
            register_fields(p, &item);
        } else if (word(p, "lifecycle")) {
            item.kind = NMF_ITEM_LIFECYCLE;
            lifecycle_fields(p, &item);
        } else if (word(p, "timer")) {
            timer_fields(p, &item);
        } else if (word(p, "order")) {
            order_fields(p, &item);
        } else if (at_word(p, "let")) {
            fail(p, "A let binding belongs inside a handler. Use a graph parameter, wire or node output here");
            break;
        } else if (word(p, "on")) {
            handler_item(p, &item);
        } else if (word(p, "const")) {
            item.kind = NMF_ITEM_CONST;
            identifier(p, &item.as.variable.name);
            if (take(p, ':'))
                single_type(p, &item.as.variable.type);
            need(p, '=');
            item.as.variable.value = selector(p, 0);
            need(p, ';');
        } else if (word(p, "generate")) {
            item.kind = NMF_ITEM_GENERATE;
            identifier(p, &item.as.generate.name);
            need_word(p, "for");
            identifier(p, &item.as.generate.variable);
            need_word(p, "in");
            item.as.generate.range = range(p);
            item.as.generate.items = items(p, depth + 1, BODY_GRAPH);
        } else if (word(p, "ref")) {
            item.kind = NMF_ITEM_REF;
            structural_name(p, &item.as.ref.name);
            need(p, ':');
            if (p->failed)
                break;
            if (!ref_object(p)) {
                fail_found(p, "Expected node, graph, edge, parameter or object but found %s");
                break;
            }

            item.as.ref.object = word_name(p);
            if (nmf_text_is(item.as.ref.object.text, "edge") && p->lex.kind == '<') {
                fail(p, "A saved edge cannot assert a type");
                break;
            }
            bool assigned = false;
            if (take(p, '<')) {
                item.as.ref.type = type_name(p);
                if (nmf_text_is(item.as.ref.object.text, "node")) {
                    nmf_guid_t guid;
                    item.as.ref.prototype_guid = prototype_selector(p, &item.as.ref.type, &guid);
                }
                /* 'node<Nop>=' lexes its closing angle and '=' as one '>='. */
                assigned = take(p, NMF_TOKEN_GREATER_EQUAL);
                if (!assigned)
                    need(p, '>');
            }
            if (!assigned)
                need(p, '=');
            item.as.ref.selector = selector(p, 0);
            if (!p->failed && nmf_text_is(item.as.ref.object.text, "edge"))
                edge_keys(p, item.as.ref.selector);
            need(p, ';');
        } else if (word(p, "delete")) {
            if (word(p, "region")) {
                item.kind = NMF_ITEM_DELETE_REGION;
                if (string(p, &item.as.remove) &&
                    (!item.as.remove.text.size || has_nul(item.as.remove.text)))
                    fail_at(p, item.as.remove.span, "A region name cannot be empty or contain NUL");
            } else {
                item.kind = NMF_ITEM_DELETE;
                structural_name(p, &item.as.remove);
            }
            need(p, ';');
        } else if (word(p, "pulse")) {
            item.kind = NMF_ITEM_PULSE;
            structural_name(p, &item.as.pulse);
            if (p->lex.kind == ':') {
                p->extensions = true;
                advance(p);
                value_type(p, &item.payload_type);
            }
            need(p, ';');
        } else if (word(p, "wire")) {
            wire_item(p, &item);
        } else if (word(p, "expose")) {
            exposure(p, &item);
        } else if (word(p, "graph")) {
            item.kind = NMF_ITEM_GRAPH;
            structural_name(p, &item.as.graph.name);
            if (p->lex.kind == '(')
                item.as.graph.bindings = dependencies(p, true);
            if (at_word(p, "with")) {
                advance(p);
                item.as.graph.arguments = type_arguments(p, NULL);
            }
            item.as.graph.items = items(p, depth + 1, BODY_GRAPH);
        } else if (word(p, "operation")) {
            operation_item(p, &item);
            if (at_word(p, "with"))
                operation_bindings(p, &item);
            else
                need(p, ';');
        } else if (word(p, "node")) {
            item.kind = NMF_ITEM_NODE;
            structural_name(p, &item.as.node.name);
            need(p, ':');
            item.as.node.type = type_name(p);
            item.as.node.prototype_guid = prototype_selector(p, &item.as.node.type, &item.as.node.guid);
            if (!item.as.node.prototype_guid && p->lex.kind == '<') {
                nmf_type_args_t *suffix = item.as.node.suffix = type_list(p, false, 0);
                if (suffix && suffix->count == 1 && !suffix->items[0].qualifier.text.data && !suffix->trailing)
                    item.as.node.operation = suffix->items[0].name;
                else
                    p->extensions = true;
            }
            if (p->lex.kind == '(') {
                item.as.node.has_arguments = true;
                item.as.node.arguments = type_arguments(p, &item.as.node.positional);
                if (p->failed)
                    break;
                if (item.as.node.positional) {
                    if (item.as.node.prototype_guid || item.as.node.operation.text.data)
                        fail_at(p, item.as.node.arguments.items[0].value->span,
                                "An exact node type cannot take compact inputs");
                    output_binding(p, &item.as.node.alias, &item.as.node.destination);
                    if (p->lex.kind == '{')
                        fail(p, "A compact node can only override slots with 'with'");
                }
            }
            if (word(p, "with")) {
                item.as.node.with_values = true;
                item.as.node.body = node_overrides(p);
            } else if (!take(p, ';')) {
                if (p->lex.kind != '{') {
                    fail_found(p, "Expected ';' or a body but found %s");
                    break;
                }
                /* A body is the node's exact slots. */
                item.as.node.exact = true;
                bool outer_slots = p->node_slots;
                p->node_slots = true;
                item.as.node.body = items(p, depth + 1, BODY_GRAPH);
                p->node_slots = outer_slots;
                slots_only(p, item.as.node.body, "A node's body lists");
                for (size_t i = 0; !p->failed && i < item.as.node.body.count; i++)
                    item.as.node.body.data[i]->as.port.given = true;
            }
        } else if (slot_kind(p, &lane, &pulse)) {
            if (!slot(p, &item, lane, pulse, false, false))
                break;
            if (item.exported && p->node_slots && !item.as.port.alias.text.data)
                fail_at(p, span_from(p, begin), "An exported output requires an alias");
            item.span = span_from(p, begin);
            if (!saved_port(p, &item, saved_active, disabled))
                break;
            item.inline_name = saved_name.text.data;
        } else if (p->lex.kind == NMF_TOKEN_IDENTIFIER ||
                   p->lex.kind == NMF_TOKEN_STRING || p->lex.kind == '[') {
            nmf_lexer_t next = p->lex;
            nmf_lexer_next(&next);
            bool operand = next.kind == NMF_TOKEN_IDENTIFIER || next.kind == NMF_TOKEN_STRING;
            if (body != BODY_GRAPH || p->node_slots || p->external)
                fail(p, "Pulse connections belong in a graph body");
            else if (p->tree->physical_routes && operand && word(p, "physical"))
                physical_route(p, &item);
            else if (at_word(p, "activation") && operand)
                activation(p, &item);
            else
                flow_item(p, &item);
        } else {
            /* Words the language reserves for declarations it does not have yet. */
            if (p->lex.kind == NMF_TOKEN_IDENTIFIER &&
                nmf_reserved_word(token_text(p), token_size(p)))
                token_error(p, NMF_DIAGNOSTIC_CAPABILITY, "%s declarations are not enabled here",
                            NULL);
            else
                fail_found(p, "Expected a declaration but found %s");
            break;
        }
        if (p->flat && !p->node_slots && !p->failed) {
            switch (item.kind) {
            case NMF_ITEM_NODE:
            case NMF_ITEM_WIRE:
            case NMF_ITEM_BINDING:
            case NMF_ITEM_FLOW:
            case NMF_ITEM_ACTIVATION:
            case NMF_ITEM_CONNECT:
            case NMF_ITEM_GENERATE:
            case NMF_ITEM_CONST:
            case NMF_ITEM_HANDLER:
                break;
            case NMF_ITEM_PORT:
                if (item.as.port.lane == NMF_PORT_LOCAL)
                    break;
                fail_at(p, span_from(p, begin), "An inline block cannot introduce graph ports");
                break;
            default:
                fail_at(p, span_from(p, begin), "Expected an inline structural item");
                break;
            }
        }
        nmf_ast_item_t *out = allocate(p, sizeof(*out));
        if (out) {
            *out = item;
            out->span = span_from(p, begin);
            out->origin = p->source;
            PUSH(p, list, out);
        }
    }
    need(p, '}');
    return (nmf_ast_items_t){list.items, list.count};
}

/* ---- Top-level declarations -------------------------------------------- */

static const nmf_ast_value_t *attribute(const nmf_ast_root_t *root, const char *name)
{
    const nmf_ast_attribute_t *a = nmf_ast_attribute(root, name);
    return a ? a->value : NULL;
}

/* The attributes declarations may carry: the kinds of declaration that take
 * each, and whether its value is a type, named as in a type's place. A
 * type's declaration writes what the host's type is (§3.10.13). */
enum {
    ON_SCRIPT = 1, ON_BLOCK = 2, ON_TYPE = 4, ON_OPERATION = 8, ON_OBJECT = 16, ON_DOCUMENT = 32,
    ON_NODE = 64, ON_GRAPH = 128, ON_OVERLAY = 256, ON_PORT = 512,
    ON_ACTION = 1024, ON_HOST_OP = 2048
};
static const struct {
    const char *name;
    unsigned on;
    bool type;
} known_attributes[] = {
    {"persist", ON_SCRIPT | ON_NODE | ON_GRAPH, false},
    {"id", ON_SCRIPT | ON_NODE | ON_GRAPH, false},
    {"file_id", ON_SCRIPT | ON_OBJECT, false}, {"base_sha256", ON_SCRIPT | ON_OBJECT | ON_DOCUMENT | ON_OVERLAY, false},
    {"guid", ON_BLOCK | ON_TYPE | ON_OPERATION, false}, {"version", ON_BLOCK, false},
    {"compatible_class", ON_BLOCK, true},  {"variable", ON_BLOCK, false},
    {"creates", ON_BLOCK, false},          {"messages", ON_BLOCK, false},
    {"editor", ON_BLOCK, false},           {"host_effects", ON_BLOCK, false},
    {"cancel_inputs", ON_BLOCK, false},    {"size", ON_TYPE, false},
    {"derives", ON_TYPE, true},            {"class", ON_TYPE, false},
    {"host_type", ON_TYPE, false},
    {"host_action", ON_ACTION, false},     {"host_operation", ON_HOST_OP, false},
    {"section", 0, false},                 {"format", 0, false},
    {"saved_by", ON_TYPE, false},          {"variable_size", ON_TYPE, false},
    {"no_endian_conversion", ON_TYPE, false}, {"components", ON_TYPE, false},
    {"active", ON_BLOCK, false},           {"name", ON_BLOCK | ON_SCRIPT | ON_NODE | ON_GRAPH, false},
    {"raw_name", ON_SCRIPT | ON_OBJECT | ON_PORT | ON_NODE, false}, {"lift", ON_SCRIPT, false},
    {"control_lift", ON_SCRIPT, false},
    {"behavior_state", ON_SCRIPT | ON_NODE | ON_GRAPH, false},
    {"priority", ON_NODE, false},
    {"layout", ON_NODE | ON_GRAPH, false},
    {"region_lift", 0, false}, {"operation", 0, false}, {"cell_type", 0, false},
    {"saved_active", ON_PORT, false}, {"disabled", ON_PORT, false},
};

/* The attribute of a name; -1 for none. */
static int known_attribute(nmf_text_t name)
{
    for (size_t i = 0; i < sizeof(known_attributes) / sizeof(*known_attributes); i++)
        if (nmf_text_is(name, known_attributes[i].name))
            return (int)i;
    return -1;
}

/* Attribute groups before a declaration are one ordered set of keys. */
static nmf_ast_value_t *saved_interface(parser_t *p);

static bool attributes(parser_t *p, nmf_ast_root_t *root, bool anchor)
{
    struct {
        nmf_ast_attribute_t *items;
        size_t count, capacity;
    } list = {0};
    bool seen[sizeof(known_attributes) / sizeof(*known_attributes)] = {0};
    nmf_ast_attribute_join_t **next = &root->attribute_joins;
    bool comma = false;
    size_t close = 0;
    while (!p->failed && p->lex.kind == '@') {
        size_t at = p->lex.span.begin;
        advance(p);
        size_t open = p->lex.span.begin;
        if (!need(p, '['))
            return false;
        if (list.count) {
            nmf_ast_attribute_join_t *join = allocate(p, sizeof(*join));
            if (!join)
                return false;
            *join = (nmf_ast_attribute_join_t){.index = list.count, .close = close, .at = at,
                                               .open = open, .comma = comma};
            *next = join;
            next = &join->next;
        }
        do {
            nmf_ast_attribute_t a = {0};
            if (p->lex.kind != NMF_TOKEN_IDENTIFIER) {
                fail_found(p, "Expected an attribute name but found %s");
                return false;
            }
            a.name = word_name(p);
            if (!a.name.text.data)
                return false;
            int known = known_attribute(a.name.text);
            if (known < 0) {
                fail_at(p, a.name.span, "Unknown attribute '%s'", a.name.text.data);
                return false;
            }
            if (seen[known]) {
                fail_at(p, a.name.span, "Duplicate attribute '%s'", a.name.text.data);
                return false;
            }
            seen[known] = true;
            if (!need(p, ':'))
                return false;
            if (anchor && nmf_text_is(a.name.text, "file_id") && p->lex.kind != NMF_TOKEN_INTEGER) {
                fail(p, "Expected a positive integer file_id");
                return false;
            }
            a.value = nmf_text_is(a.name.text, "persist") ? saved_interface(p) :
                      !anchor && known_attributes[known].type ? type_value(p) : value(p, 0);
            if (!a.value)
                return false;
            if (nmf_text_is(a.name.text, "id") &&
                (a.value->kind != NMF_VALUE_UNSIGNED || !a.value->as.unsigned_integer ||
                 a.value->as.unsigned_integer > UINT32_MAX)) {
                fail_at(p, a.value->span, "Object id must be a positive 32-bit integer");
                return false;
            }
            PUSH(p, list, a);
            comma = take(p, ',');
        } while (comma && p->lex.kind != ']');
        close = p->lex.span.begin;
        if (!need(p, ']'))
            return false;
    }
    root->attributes = list.items;
    root->attribute_count = list.count;
    return !p->failed;
}

static bool set_priority(parser_t *p, const nmf_ast_value_t *value, nmf_ast_priority_t *out)
{
    if (!value)
        return false;
    int64_t priority;
    if (value->kind == NMF_VALUE_SIGNED &&
        value->as.signed_integer >= INT32_MIN && value->as.signed_integer <= INT32_MAX)
        priority = value->as.signed_integer;
    else if (value->kind == NMF_VALUE_UNSIGNED && value->as.unsigned_integer <= INT32_MAX)
        priority = (int64_t)value->as.unsigned_integer;
    else {
        fail_at(p, value->span, "priority must be a signed 32-bit integer");
        return false;
    }
    *out = (nmf_ast_priority_t){(int32_t)priority, value->span, true};
    return true;
}

static bool set_layout(parser_t *p, const nmf_ast_value_t *v, nmf_layout_rect_t *rect)
{
    if (!v)
        return false;
    if (v->kind != NMF_VALUE_RECORD || v->record_base || !v->as.record.count) {
        fail_at(p, v->span, "layout needs a nonempty record of editor rectangle fields");
        return false;
    }
    for (size_t i = 0; i < v->as.record.count; ++i) {
        const nmf_ast_field_t *entry = &v->as.record.fields[i];
        size_t field = 0;
        while (field < NMF_LAYOUT_FIELD_COUNT && !nmf_text_is(entry->key, nmf_layout_field_name(field)))
            field++;
        if (field == NMF_LAYOUT_FIELD_COUNT) {
            fail_at(p, entry->value->span, "Unknown layout field '%.*s'", (int)entry->key.size, entry->key.data);
            return false;
        }
        const nmf_ast_value_t *value = entry->value;
        double n = value->kind == NMF_VALUE_REAL ? value->as.real
                 : value->kind == NMF_VALUE_SIGNED ? (double)value->as.signed_integer
                 : value->kind == NMF_VALUE_UNSIGNED ? (double)value->as.unsigned_integer : NAN;
        if (!isfinite(n) || fabs(n) > FLT_MAX || (n != 0 && (float)n == 0) ||
            (field >= NMF_LAYOUT_WIDTH && n < 0)) {
            fail_at(p, value->span, field >= NMF_LAYOUT_WIDTH
                        ? "layout dimensions need a nonnegative finite float"
                        : "layout coordinates need a finite float");
            return false;
        }
        rect->fields |= 1u << field;
        rect->values[field] = (float)n;
    }
    return true;
}

static const nmf_ast_attribute_t *foreign(const nmf_ast_root_t *, unsigned);

/* `@[saved_active: true]` before a pulse, `@[disabled: true]` before a pin
 * or target, `@[raw_name: "..."]` before a node slot in a with block: the
 * state and name it was saved with. */
static bool port_attributes(parser_t *p, bool *saved_active, bool *disabled,
                            nmf_ast_name_t *raw_name, const nmf_ast_item_attributes_t **spelling)
{
    nmf_ast_root_t annotation = {0};
    if (!attributes(p, &annotation, false))
        return false;
    const nmf_ast_attribute_t *other = foreign(&annotation, ON_PORT);
    if (other) {
        fail_at(p, other->name.span, "Attribute '%s' is not allowed on a slot", other->name.text.data);
        return false;
    }
    const nmf_ast_value_t *values[] = {attribute(&annotation, "saved_active"), attribute(&annotation, "disabled")};
    bool *flags[] = {saved_active, disabled};
    for (int i = 0; i < 2; i++) {
        if (values[i] && (values[i]->kind != NMF_VALUE_BOOL || !values[i]->as.boolean)) {
            fail_at(p, values[i]->span, "Expected true");
            return false;
        }
        *flags[i] = values[i] != NULL;
    }
    const nmf_ast_value_t *rn = attribute(&annotation, "raw_name");
    if (rn) {
        if (!raw_name) {
            fail_at(p, rn->span, "raw_name on a slot belongs in a node's with block or an anchored script");
            return false;
        }
        if (rn->kind != NMF_VALUE_STRING || has_nul(rn->as.text)) {
            fail_at(p, rn->span, "raw_name on a node slot must be a string without NUL");
            return false;
        }
        *raw_name = (nmf_ast_name_t){.text = rn->as.text, .quoted = true, .span = rn->span};
    }
    if (spelling && annotation.attribute_count > 1) {
        nmf_ast_item_attributes_t *saved = allocate(p, sizeof(*saved));
        if (!saved)
            return false;
        saved->items = annotation.attributes;
        saved->count = annotation.attribute_count;
        saved->joins = annotation.attribute_joins;
        *spelling = saved;
    }
    return true;
}
static bool saved_port(parser_t *p, nmf_ast_item_t *item, bool saved_active, bool disabled)
{
    if (saved_active && !item->as.port.pulse) {
        fail_at(p, item->span, "saved_active marks a pulse");
        return false;
    }
    if (disabled && (item->as.port.pulse ||
                     (item->as.port.lane != NMF_PORT_IN && item->as.port.lane != NMF_PORT_TARGET))) {
        fail_at(p, item->span, "disabled marks a pin or a target");
        return false;
    }
    item->as.port.saved_active = saved_active;
    item->as.port.disabled = disabled;
    return true;
}

static bool identity_attribute(parser_t *p, nmf_ast_item_t *item)
{
    nmf_ast_root_t annotation = {0};
    if (!attributes(p, &annotation, false))
        return false;
    if (annotation.attribute_count != 1 || !attribute(&annotation, "id") ||
        !(at_word(p, "in") || at_word(p, "out") || at_word(p, "link"))) {
        fail_at(p, annotation.attributes[0].name.span, "Expected only id on a pulse or link");
        return false;
    }
    nmf_ast_item_attributes_t *saved = allocate(p, sizeof(*saved));
    if (!saved)
        return false;
    saved->items = annotation.attributes;
    saved->count = 1;
    item->annotations = saved;
    return true;
}

static bool item_attributes(parser_t *p, nmf_ast_item_t *item, bool node)
{
    nmf_ast_root_t annotation = {0};
    if (!attributes(p, &annotation, false))
        return false;
    const nmf_ast_value_t *id = attribute(&annotation, "id");
    if (attribute(&annotation, "persist") && !p->persistent) {
        fail_at(p, annotation.attributes[0].name.span, "Expected a persistent hosted script");
        return false;
    }
    if (id && !p->identified) {
        fail_at(p, id->span, "A node or graph id requires a hosted script with an id");
        return false;
    }
    const nmf_ast_attribute_t *other = foreign(&annotation, node ? ON_NODE : ON_GRAPH);
    if (other) {
        fail_at(p, other->name.span, "Attribute '%s' is not allowed on a %s",
                other->name.text.data, node ? "node" : "graph");
        return false;
    }
    const nmf_ast_value_t *raw_name = attribute(&annotation, "raw_name");
    if (raw_name) {
        if (!p->tree->physical_routes) {
            fail_at(p, raw_name->span, "Attribute 'raw_name' is not allowed on a node");
            return false;
        }
        if (raw_name->kind != NMF_VALUE_STRING || has_nul(raw_name->as.text)) {
            fail_at(p, raw_name->span, "raw_name on a node must be a string without NUL");
            return false;
        }
        item->inline_name = raw_name->as.text.data;
    }
    const nmf_ast_value_t *priority = attribute(&annotation, "priority"),
                          *layout = attribute(&annotation, "layout"),
                          *state = attribute(&annotation, "behavior_state");
    nmf_ast_item_attributes_t *saved = allocate(p, sizeof(*saved));
    if (!saved || (priority && !set_priority(p, priority, &item->as.node.priority)) ||
        (layout && !set_layout(p, layout, &saved->layout)) || (state && !saved_behavior_state(p, state)))
        return false;
    const nmf_ast_value_t *name = attribute(&annotation, "name");
    if (name && (!p->hosted || name->kind != NMF_VALUE_STRING || !name->as.text.size || has_nul(name->as.text))) {
        fail_at(p, name->span, "A public name requires a hosted script and a nonempty string without NUL");
        return false;
    }
    saved->public_name = name ? name->as.text.data : NULL;
    saved->behavior_state = state;
    saved->items = annotation.attributes;
    saved->count = annotation.attribute_count;
    saved->joins = annotation.attribute_joins;
    item->annotations = saved;
    return true;
}

static void constant(parser_t *p, nmf_ast_root_t *root)
{
    root->kind = NMF_ROOT_CONST;
    identifier(p, &root->name);
    if (take(p, ':'))
        single_type(p, &root->as.constant.type);
    need(p, '=');
    root->as.constant.value = selector(p, 0);
    need(p, ';');
}

/* (name: Type = default, ...) after a block's name: its compile-time
 * parameters. A block without them writes no parentheses. */
static void parameters(parser_t *p, nmf_ast_root_t *root)
{
    struct {
        nmf_ast_parameter_t *items;
        size_t count, capacity;
    } list = {0};
    need(p, '(');
    if (!p->failed && p->lex.kind == ')') {
        if (root->kind == NMF_ROOT_ACTION) {
            advance(p);
            return;
        }
        fail(p, "A block without parameters is written 'block Name { ... }'");
        return;
    }
    while (!p->failed) {
        nmf_ast_parameter_t parameter = {0};
        if (dependency_kind(p)) {
            parameter.dependency = allocate(p, sizeof(*parameter.dependency));
            if (!parameter.dependency || !dependency(p, parameter.dependency, DEP_PARAM, root->flat))
                break;
            parameter.name = parameter.dependency->name;
            if (root->kind == NMF_ROOT_ACTION && parameter.dependency->is_bank)
                fail_at(p, parameter.name.span, "An action cannot bind a dependency bank");
            else if (root->kind == NMF_ROOT_ACTION && parameter.dependency->kind == NMF_DEP_SCRIPT)
                fail_at(p, parameter.name.span, "An action cannot bind a script");
        } else {
            identifier(p, &parameter.name);
            need(p, ':');
            if (root->kind == NMF_ROOT_ACTION) {
                value_type(p, &parameter.value_type);
                parameter.type = parameter.value_type.name;
            } else
                single_type(p, &parameter.type);
            if (root->kind != NMF_ROOT_ACTION && take(p, '='))
                parameter.fallback = selector(p, 0);
        }
        PUSH(p, list, parameter);
        if (!take(p, ',') || (p->lex.kind == ')'))
            break;
    }
    need(p, ')');
    root->as.block.parameters = list.items;
    root->as.block.parameter_count = list.count;
}

static bool saved_name(parser_t *p, const nmf_ast_value_t *name)
{
    if (!name)
        return false;
    if (name->kind == NMF_VALUE_NONE || name->kind == NMF_VALUE_BYTES ||
        (name->kind == NMF_VALUE_STRING && !has_nul(name->as.text)))
        return true;
    fail_at(p, name->span, "raw_name must be a string without NUL, bytes, or none");
    return false;
}

static bool saved_operation(parser_t *p, const nmf_ast_value_t *operation)
{
    if (!operation)
        return false;
    const nmf_ast_value_t *guid = nmf_ast_record_field(operation, "guid");
    const nmf_ast_value_t *inputs = nmf_ast_record_field(operation, "inputs");
    const nmf_ast_value_t *result = nmf_ast_record_field(operation, "result");
    if (guid && inputs && result && operation->as.record.count == 3 &&
        guid->kind == NMF_VALUE_GUID && result->kind == NMF_VALUE_GUID &&
        inputs->kind == NMF_VALUE_ARRAY && inputs->as.array.count == 2 &&
        inputs->as.array.items[0]->kind == NMF_VALUE_GUID && inputs->as.array.items[1]->kind == NMF_VALUE_GUID)
        return true;
    fail_at(p, operation->span, "An operation assertion needs a GUID, two input type GUIDs and a result type GUID");
    return false;
}

static bool saved_behavior_state(parser_t *p, const nmf_ast_value_t *state)
{
    if (!state)
        return false;
    if (state->kind != NMF_VALUE_RECORD || state->record_base || !state->as.record.count) {
        fail_at(p, state->span, "behavior_state must be a nonempty record");
        return false;
    }
    for (size_t i = 0; i < state->as.record.count; i++) {
        const nmf_ast_field_t *field = &state->as.record.fields[i];
        const nmf_ast_value_t *v = field->value;
        bool signed_field = nmf_text_is(field->key, "priority") || nmf_text_is(field->key, "compatible_class");
        bool unsigned_field = nmf_text_is(field->key, "flags") || nmf_text_is(field->key, "runtime_flags") ||
                              nmf_text_is(field->key, "version") || nmf_text_is(field->key, "activity");
        if (!signed_field && !unsigned_field) {
            fail_at(p, v->span, "Unknown behavior_state field '%s'", field->key.data);
            return false;
        }
        if ((v->kind == NMF_VALUE_UNSIGNED &&
             v->as.unsigned_integer <= (signed_field ? INT32_MAX : UINT32_MAX)) ||
            (signed_field && v->kind == NMF_VALUE_SIGNED && v->as.signed_integer >= INT32_MIN &&
             v->as.signed_integer <= INT32_MAX))
            continue;
        fail_at(p, v->span, "behavior_state.%s must be a %s 32-bit integer", field->key.data,
                signed_field ? "signed" : "unsigned");
        return false;
    }
    return true;
}

/* An anchor can be split across groups and the metadata may precede
 * the identity. Validate the merged set against the saved item kind. */
/* `with { @[file_id: N] pin Name = value; ... }` after an anchored native
 * node: its pins whose sources are the constant locals N. */
static bool pin_values(parser_t *p, nmf_ast_record_t *record)
{
    struct {
        nmf_ast_pin_value_t *items;
        size_t count, capacity;
    } list = {0};
    if (!need(p, '{'))
        return false;
    while (!p->failed && p->lex.kind != '}') {
        nmf_ast_pin_value_t entry = {0};
        nmf_ast_root_t annotation = {0};
        const nmf_span_t at = p->lex.span;
        if (p->lex.kind != '@') {
            fail_found(p, "Expected @[file_id: N] before a with value of an anchored node but found %s");
            return false;
        }
        if (!attributes(p, &annotation, true))
            return false;
        const nmf_ast_value_t *id = annotation.attribute_count == 1 &&
                                            nmf_text_is(annotation.attributes[0].name.text, "file_id")
                                        ? annotation.attributes[0].value
                                        : NULL;
        if (!id || id->kind != NMF_VALUE_UNSIGNED || !id->as.unsigned_integer ||
            id->as.unsigned_integer > UINT32_MAX) {
            fail_at(p, at, "A with value of an anchored node takes only a positive 32-bit file_id");
            return false;
        }
        entry.file_id = (uint32_t)id->as.unsigned_integer;
        if (!need_word(p, "pin"))
            return false;
        if (take(p, '[')) {
            uint64_t index = 0;
            if (!integer(p, &index) || !need(p, ']'))
                return false;
            entry.index = (uint32_t)index;
        } else {
            bool have = p->lex.kind == NMF_TOKEN_STRING ? string(p, &entry.pin)
                                                         : structural_name(p, &entry.pin);
            if (!have)
                return false;
            if (!entry.pin.text.size || has_nul(entry.pin.text)) {
                fail_at(p, entry.pin.span, "A pin written by name needs a name without NUL");
                return false;
            }
        }
        if (!need(p, '='))
            return false;
        entry.value = selector(p, 0);
        if (p->failed || !need(p, ';'))
            return false;
        for (size_t i = 0; i < list.count; i++) {
            const nmf_ast_pin_value_t *other = &list.items[i];
            if (other->file_id == entry.file_id) {
                fail_at(p, at, "Local %u is written twice", entry.file_id);
                return false;
            }
            if (entry.pin.text.size ? nmf_text_equal(other->pin.text, entry.pin.text)
                                    : !other->pin.text.size && other->index == entry.index) {
                fail_at(p, at, "A pin is given two values");
                return false;
            }
        }
        PUSH(p, list, entry);
    }
    if (!list.count) {
        fail(p, "An empty with gives no values");
        return false;
    }
    record->pin_values = list.items;
    record->pin_value_count = list.count;
    return need(p, '}');
}

static bool record_anchor(parser_t *p, nmf_ast_record_t *record)
{
    nmf_ast_root_t annotation = {0};
    if (!attributes(p, &annotation, true))
        return false;
    nmf_ast_item_attributes_t *saved = allocate(p, sizeof(*saved));
    if (!saved)
        return false;
    saved->items = annotation.attributes;
    saved->count = annotation.attribute_count;
    saved->joins = annotation.attribute_joins;
    record->annotations = saved;
    for (size_t i = 0; i < saved->count; ++i) {
        nmf_ast_name_t key = saved->items[i].name;
        nmf_ast_value_t *literal = saved->items[i].value;
        if (nmf_text_is(key.text, "file_id")) {
            if (literal->kind != NMF_VALUE_UNSIGNED || !literal->as.unsigned_integer ||
                literal->as.unsigned_integer > UINT32_MAX) {
                fail_at(p, key.span, "An item anchor needs a positive 32-bit file_id");
                return false;
            }
            record->file_id = (uint32_t)literal->as.unsigned_integer;
        } else if (nmf_text_is(key.text, "raw_name") && !record->raw_name) {
            record->raw_name = literal;
            if (!saved_name(p, record->raw_name))
                return false;
        } else if (nmf_text_is(key.text, "region_lift") && !record->region_lift) {
            const nmf_ast_value_t *format = literal;
            if (!format || format->kind != NMF_VALUE_STRING ||
                !nmf_text_is(format->as.text, NMF_EVENTS_LIFT)) {
                fail_at(p, key.span, "Unknown region lift format");
                return false;
            }
            record->region_lift = true;
        } else if (nmf_text_is(key.text, "saved_active") && !record->saved_active) {
            if (literal->kind != NMF_VALUE_BOOL || !literal->as.boolean) {
                fail_at(p, literal->span, "Expected true");
                return false;
            }
            record->saved_active = true;
        } else if (nmf_text_is(key.text, "operation") && !record->operation) {
            record->operation = literal;
            if (!saved_operation(p, record->operation))
                return false;
        } else if (nmf_text_is(key.text, "cell_type") && !record->cell_type) {
            record->cell_type = literal;
            if (!record->cell_type || record->cell_type->kind != NMF_VALUE_GUID) {
                fail_at(p, key.span, "cell_type must be a type GUID");
                return false;
            }
        } else if (nmf_text_is(key.text, "priority") && !record->priority.present) {
            if (!set_priority(p, literal, &record->priority))
                return false;
        } else if (nmf_text_is(key.text, "layout") && !record->layout_literal) {
            record->layout_literal = literal;
            if (!set_layout(p, record->layout_literal, &record->layout))
                return false;
        } else if (nmf_text_is(key.text, "behavior_state") && !record->behavior_state.fields) {
            const nmf_ast_value_t *state = literal;
            if (!saved_behavior_state(p, state))
                return false;
            record->behavior_state = (nmf_ast_behavior_state_t){state, true};
        } else if (nmf_text_is(key.text, "disabled") && !record->saved_disabled) {
            if (literal->kind != NMF_VALUE_BOOL || !literal->as.boolean) {
                fail_at(p, literal->span, "Expected true");
                return false;
            }
            record->saved_disabled = true;
        } else {
            fail_at(p, key.span, "Duplicate or unknown anchor attribute '%s'", key.text.data);
            return false;
        }
    }
    if (record->region_lift && (!record->file_id || !at_word(p, "graph"))) {
        fail(p, "A lifted region needs a graph with a file_id");
        return false;
    }
    if (!record->file_id && (record->raw_name || record->saved_active ||
                             record->operation || record->cell_type)) {
        fail(p, "Saved identity attributes require file_id");
        return false;
    }
    if ((record->layout_literal || record->behavior_state.fields) &&
        !at_word(p, "node") && !at_word(p, "graph")) {
        fail_found(p, record->behavior_state.fields
                          ? "Expected a node or graph after behavior_state but found %s"
                          : "Expected a node or graph after layout but found %s");
        return false;
    }
    if (record->saved_disabled &&
        !at_word(p, "pin") && !at_word(p, "target") && !at_word(p, "expose") && !at_word(p, "link")) {
        fail_found(p, "Expected a pin, target, exposure or data link after disabled but found %s");
        return false;
    }
    nmf_port_kind_t lane;
    bool pulse = false;
    bool port = slot_kind(p, &lane, &pulse);
    if (record->saved_active && !(port && pulse)) {
        fail_found(p, "Expected a pulse port after saved_active but found %s");
        return false;
    }
    if (record->operation && !at_word(p, "node")) {
        fail_found(p, "Expected a node after the operation assertion but found %s");
        return false;
    }
    if (record->cell_type && !at_word(p, "node")) {
        fail_found(p, "Expected a node after the cell_type assertion but found %s");
        return false;
    }
    if (record->priority.present && !at_word(p, "node")) {
        fail_found(p, "Expected a node after priority but found %s");
        return false;
    }
    if (record->raw_name) {
        if (!port && !at_word(p, "node") && !at_word(p, "graph")) {
            fail_found(p, "Expected an interface slot, local, node or graph after the raw_name assertion but found %s");
            return false;
        }
    } else if (record->file_id && !(port && (pulse || lane == NMF_PORT_LOCAL || lane == NMF_PORT_SETTING)) &&
               !at_word(p, "graph") && !at_word(p, "node") && !at_word(p, "link") &&
               !at_word(p, "wire") && !at_word(p, "operation")) {
        fail_found(p, "Expected a pulse port, graph, node, operation or named link after the file_id anchor but found %s");
        return false;
    }
    return true;
}

static bool raw_record_head(parser_t *p, nmf_ast_record_t *record, bool document)
{
    if (p->lex.kind != NMF_TOKEN_IDENTIFIER) {
        fail_found(p, "Expected a raw record kind but found %s");
        return false;
    }
    const bool self = !document && at_word(p, "self");
    const bool behavior = !document && at_word(p, "behavior");
    const bool known = document ? at_word(p, "object")
                                : self || behavior || at_word(p, "io") || at_word(p, "parameter") ||
                                  at_word(p, "operation") || at_word(p, "link");
    if (!known) {
        fail_found(p, document ? "Expected a raw object but found %s"
                               : "Expected self, behavior, io, parameter, operation or link but found %s");
        return false;
    }
    record->object = word_name(p);
    if (self)
        record->symbol = record->object;
    else if (!(document ? identifier(p, &record->symbol) : structural_name(p, &record->symbol)))
        return false;
    return need(p, '=');
}

/* The items of an anchored script: raw records, `raw kind symbol = { ... };`,
 * nodes that stand for instances of blocks with identity,
 * `node name: Alias.Block;`, operations that stand for parameter operations,
 * `operation o_7: Alias.Op(Type, Type) -> Type;`, and what their inputs
 * read, `link o_5 -> o_7.pin[0];`. Simple pulse graphs can also assert
 * their interface, children and control links with ordinary items or named links. */
/* Whether a record of an anchored script, at any depth, is called `name`. */
static bool record_named(const nmf_ast_record_t *list, size_t count, nmf_text_t name)
{
    for (size_t i = 0; i < count; i++) {
        if (nmf_text_equal(list[i].symbol.text, name))
            return true;
        const nmf_ast_item_t *v = list[i].item;
        if (v && v->kind == NMF_ITEM_GRAPH && record_named(v->as.graph.records, v->as.graph.record_count, name))
            return true;
    }
    return false;
}

static void resolve_endpoint(parser_t *p, const nmf_ast_root_t *script, nmf_ast_expr_t **e)
{
    const nmf_ast_expr_t *path = *e;
    nmf_text_t written;
    if (!nmf_ast_endpoint_name(path, &written))
        return;
    for (size_t i = 0; i < script->as.script.parameter_name_count; i++) {
        const nmf_ast_parameter_name_t *named = &script->as.script.parameter_names[i];
        if (!nmf_text_equal(named->name.text, written))
            continue;
        nmf_ast_expr_t *selector = nmf_ast_new_file_selector(p->arena, named->file_id);
        if (!selector) {
            out_of_memory(p);
            return;
        }
        selector->span = path->span;
        *e = selector;
        return;
    }
}

/* Write each name a ref gives back as the file_id(N) it stands for, in the
 * links of the script and of its graphs. */
static void resolve_parameter_names(parser_t *p, const nmf_ast_root_t *script, nmf_ast_record_t *list, size_t count)
{
    for (size_t i = 0; i < count && !p->failed; i++) {
        nmf_ast_item_t *v = list[i].item;
        if (v && v->kind == NMF_ITEM_GRAPH)
            resolve_parameter_names(p, script, v->as.graph.records, v->as.graph.record_count);
        else if (v && v->kind == NMF_ITEM_CONNECT) {
            resolve_endpoint(p, script, &v->as.connect.from);
            resolve_endpoint(p, script, &v->as.connect.to);
        }
    }
}

/* ref Name: parameter = parameter(file_id: N);
 * ref Name: parameter<Type> = parameter(file_id: N); */
static bool parameter_name(parser_t *p, nmf_ast_parameter_name_t *out)
{
    if (!need_word(p, "ref") || !structural_name(p, &out->name) || !need(p, ':') ||
        !need_word(p, "parameter"))
        return false;
    bool assigned = false;
    if (take(p, '<')) {
        if (!structural_name(p, &out->type))
            return false;
        /* 'parameter<int>=' lexes its closing angle and '=' as one '>='. */
        assigned = take(p, NMF_TOKEN_GREATER_EQUAL);
        if (!assigned && !need(p, '>'))
            return false;
    }
    if ((!assigned && !need(p, '=')) || !need_word(p, "parameter") || !need(p, '(') ||
        !need_word(p, "file_id") || !need(p, ':'))
        return false;
    nmf_span_t digits = p->lex.span;
    uint64_t id = 0;
    if (!integer(p, &id) || !need(p, ')') || !need(p, ';'))
        return false;
    if (!id || id > UINT32_MAX - 1) {
        fail_at(p, digits, "A parameter's file ID must be from 1 to 4294967294");
        return false;
    }
    out->file_id = (uint32_t)id;
    return true;
}

static bool records(parser_t *p, unsigned depth, bool document, bool lifted, const nmf_ast_value_t *control_lift,
                    nmf_ast_root_t *script, nmf_ast_record_t **out, size_t *count)
{
    struct {
        nmf_ast_record_t *items;
        size_t count, capacity;
    } list = {0};
    struct {
        nmf_ast_parameter_name_t *items;
        size_t count, capacity;
    } names = {0};
    if (depth > BLOCK_DEPTH) {
        fail(p, "Graph bodies are nested too deeply");
        return false;
    }
    if (!need(p, '{'))
        return false;
    const bool events = control_lift && nmf_text_is(control_lift->as.text, NMF_EVENTS_LIFT);
    while (!p->failed && p->lex.kind != '}') {
        nmf_ast_record_t record = {0};
        const size_t begin = p->lex.span.begin;
        if (script && at_word(p, "ref")) {
            nmf_ast_parameter_name_t named = {0};
            if (!parameter_name(p, &named))
                return false;
            for (size_t i = 0; i < names.count; i++)
                if (nmf_text_equal(names.items[i].name.text, named.name.text))
                    fail_at(p, named.name.span, "Duplicate ref '%s'", named.name.text.data);
            PUSH(p, names, named);
            continue;
        }
        if (document || at_word(p, "raw")) {
            if (!need_word(p, "raw") || !raw_record_head(p, &record, document))
                return false;
            for (size_t i = 0; i < list.count; i++)
                if (nmf_text_equal(list.items[i].symbol.text, record.symbol.text))
                    fail_at(p, record.symbol.span, "Duplicate raw record '%s'", record.symbol.text.data);
            if (p->lex.kind != '{') {
                fail_found(p, "Expected a record but found %s");
                return false;
            }
            record.data = value(p, 0);
            if (!record.data || !need(p, ';'))
                return false;
            PUSH(p, list, record);
            continue;
        }
        if (p->lex.kind == '@' && !record_anchor(p, &record))
            return false;
        nmf_port_kind_t lane;
        bool pulse;
        bool port = slot_kind(p, &lane, &pulse);
        bool graph = at_word(p, "graph");
        bool expose = at_word(p, "expose");
        bool wire = at_word(p, "wire");
        bool handler = at_word(p, "on");
        if (at_word(p, "flow")) {
            fail(p, "Anchored edges require exact records; use a managed region to add a route");
            return false;
        }
        bool internal = at_word(p, "pulse");
        bool timer = at_word(p, "timer");
        bool machine = at_word(p, "fsm");
        bool lifecycle = at_word(p, "lifecycle");
        bool order = at_word(p, "order");
        bool reg = at_word(p, "reg");
        if (handler && !control_lift) {
            fail(p, "An anchored handler requires control_lift on this script");
            return false;
        }
        if (!events && (internal || timer || machine || reg || lifecycle || order)) {
            fail(p, "Anchored '%.*s' requires control_lift " NMF_EVENTS_LIFT,
                 (int)token_size(p), token_text(p));
            return false;
        }
        if (port || graph || expose || wire || handler || internal || timer || machine || lifecycle ||
            order || reg || at_word(p, "operation") || at_word(p, "link")) {
            bool operation = at_word(p, "operation");
            record.item = allocate(p, sizeof(*record.item));
            if (!record.item)
                return false;
            if (port) {
                record.object.text = nmf_arena_text(p->arena, token_text(p), token_size(p));
                if (!record.object.text.data) {
                    out_of_memory(p);
                    return false;
                }
                if (!slot(p, record.item, lane, pulse, false, false))
                    return false;
                record.symbol = record.item->as.port.name;
            } else {
                record.object = word_name(p);
                if (graph) {
                    record.item->kind = NMF_ITEM_GRAPH;
                    if (!structural_name(p, &record.symbol))
                        return false;
                    if (record.region_lift) {
                        if (depth) {
                            fail(p, "A lifted region must be a direct child of the script");
                            return false;
                        }
                        record.item->as.graph.items = items(p, depth + 1, BODY_GRAPH);
                    } else if (!records(p, depth + 1, false, lifted, NULL, NULL, &record.item->as.graph.records,
                                        &record.item->as.graph.record_count))
                        return false;
                    record.item->as.graph.name = record.symbol;
                } else if (expose) {
                    exposure(p, record.item);
                    record.symbol = record.item->as.expose.name;
                } else if (operation) {
                    operation_item(p, record.item);
                    need(p, ';');
                    record.symbol = record.item->as.operation.name;
                } else if (wire) {
                    if (record.file_id ? !lifted : !events) {
                        fail_at(p, record.object.span, record.file_id
                                ? "An anchored wire with file_id requires a wire lift format"
                                : "A wire without file_id requires control_lift " NMF_EVENTS_LIFT);
                        return false;
                    }
                    wire_item(p, record.item);
                    record.symbol = record.item->as.wire.name;
                } else if (internal) {
                    record.item->kind = NMF_ITEM_PULSE;
                    structural_name(p, &record.item->as.pulse);
                    need(p, ';');
                    record.symbol = record.item->as.pulse;
                } else if (timer) {
                    timer_fields(p, record.item);
                    record.symbol = record.item->as.timer.name;
                } else if (machine) {
                    machine_fields(p, record.item, depth);
                    record.symbol = record.item->as.fsm.name;
                } else if (handler) {
                    handler_item(p, record.item);
                    record.symbol = record.item->as.handler.name;
                } else if (lifecycle) {
                    record.item->kind = NMF_ITEM_LIFECYCLE;
                    lifecycle_fields(p, record.item);
                } else if (order) {
                    order_fields(p, record.item);
                } else if (reg) {
                    register_fields(p, record.item);
                    record.symbol = record.item->as.variable.name;
                } else {
                    record.item->as.connect.file_id = record.file_id;
                    record.file_id = 0;
                    saved_connection(p, record.item);
                    record.symbol = record.item->as.connect.name;
                }
            }
            record.item->span = span_from(p, begin);
            record.item->origin = p->source;
            if (p->failed)
                return false;
            if (record.saved_disabled &&
                ((record.item->kind == NMF_ITEM_EXPOSE && record.item->as.expose.output) ||
                 (record.item->kind == NMF_ITEM_CONNECT && record.item->as.connect.name.text.data))) {
                fail_at(p, record.object.span, "disabled asserts a saved data input");
                return false;
            }
            for (size_t i = 0; record.symbol.text.data && i < list.count; i++)
                if (nmf_text_equal(list.items[i].symbol.text, record.symbol.text))
                    fail_at(p, record.symbol.span, "Duplicate item '%s'", record.symbol.text.data);
            PUSH(p, list, record);
            continue;
        }
        if (!at_word(p, "node")) {
            fail_found(p, "Expected 'raw' but found %s");
            return false;
        }
        record.object = word_name(p);
        if (!structural_name(p, &record.symbol) || !need(p, ':'))
            return false;
        record.type = type_name(p);
        /* A verified standalone lift covers the whole node, including
         * its saved slot shape, priority and connections. */
        if (events && !record.file_id) {
            record.item = allocate(p, sizeof(*record.item));
            if (!record.item)
                return false;
            record.item->kind = NMF_ITEM_NODE;
            record.item->as.node.name = record.symbol;
            record.item->as.node.type = record.type;
            record.item->as.node.priority = record.priority;
            record.priority = (nmf_ast_priority_t){0};
            record.type = (nmf_ast_type_name_t){0};
        }
        if (p->failed)
            return false;
        if (record.item && p->lex.kind == '{') {
            record.item->as.node.exact = true;
            record.item->as.node.body = items(p, depth + 1, BODY_GRAPH);
            slots_only(p, record.item->as.node.body, "A lifted node's body lists");
            if (p->failed)
                return false;
        } else if (record.file_id && !record.item && word(p, "with")) {
            if (!pin_values(p, &record))
                return false;
        } else if (!need(p, ';'))
            return false;
        for (size_t i = 0; i < list.count; i++)
            if (nmf_text_equal(list.items[i].symbol.text, record.symbol.text))
                fail_at(p, record.symbol.span, "Duplicate item '%s'", record.symbol.text.data);
        PUSH(p, list, record);
    }
    *out = list.items;
    *count = list.count;
    if (script && !p->failed) {
        for (size_t i = 0; i < names.count; i++)
            if (record_named(list.items, list.count, names.items[i].name.text)) {
                fail_at(p, names.items[i].name.span, "A ref cannot share the name '%s' with a declaration",
                        names.items[i].name.text.data);
                return false;
            }
        script->as.script.parameter_names = names.items;
        script->as.script.parameter_name_count = names.count;
        resolve_parameter_names(p, script, list.items, list.count);
    }
    return need(p, '}');
}

/* An attribute the kind of declaration does not take, or NULL. */
static const nmf_ast_attribute_t *foreign(const nmf_ast_root_t *root, unsigned kind)
{
    for (size_t i = 0; i < root->attribute_count; i++)
        if (!(known_attributes[known_attribute(root->attributes[i].name.text)].on & kind))
            return &root->attributes[i];
    return NULL;
}

static bool root_anchor(parser_t *p, const nmf_ast_root_t *root, const char *kind)
{
    const nmf_ast_value_t *id = attribute(root, "file_id"),
                          *hash = attribute(root, "base_sha256"),
                          *original_name = attribute(root, "raw_name");
    if (!id || id->kind != NMF_VALUE_UNSIGNED || !id->as.unsigned_integer ||
        !hash || hash->kind != NMF_VALUE_STRING || hash->as.text.size != 64) {
        const nmf_ast_value_t *site = id ? id : hash ? hash : original_name;
        fail_at(p, site ? site->span : p->lex.span,
                "An anchored %s needs a positive file_id and a 64-digit base_sha256", kind);
        return false;
    }
    for (size_t i = 0; i < 64; i++)
        if (!nmf_ascii_hex(hash->as.text.data[i]))
            fail_at(p, hash->span, "base_sha256 must be hexadecimal");
    return (!original_name || saved_name(p, original_name)) && !p->failed;
}

#include "objects_parse.inc"

static nmf_ast_value_t *saved_interface(parser_t *p)
{
    return object_fields(p, 1, OBJECT_BODY);
}

/* `{key: value, ...}`: a record of values, as an object's fields are
 * written with explicit document references or file selectors. */
static nmf_ast_expr_t *record_literal(parser_t *p)
{
    return value_expr(p, object_value(p, 1, OBJECT_LITERAL));
}

static bool object_declaration(parser_t *p, nmf_ast_root_t *root)
{
    if (!root->attribute_count)
        return authored_object(p, root, NMF_ROOT_OBJECT);
    const nmf_ast_attribute_t *other = foreign(root, ON_OBJECT);
    if (other) {
        fail_at(p, other->name.span, "An object cannot have the attribute '%s'", other->name.text.data);
        return false;
    }
    if (!root_anchor(p, root, "object") || !structural_name(p, &root->name) || !need(p, ':') ||
        !qualified_type(p, &root->as.object.type))
        return false;
    if (p->lex.kind != '{') {
        fail_found(p, "Expected an object record but found %s");
        return false;
    }
    root->kind = NMF_ROOT_EXACT_OBJECT;
    root->as.object.fields = value(p, 0);
    return root->as.object.fields != NULL;
}

static bool document_declaration(parser_t *p, nmf_ast_root_t *root)
{
    if (!root->attribute_count)
        return authored_object(p, root, NMF_ROOT_DOCUMENT);
    const nmf_ast_attribute_t *other = foreign(root, ON_DOCUMENT);
    if (other) {
        fail_at(p, other->name.span, "A document cannot have the attribute '%s'", other->name.text.data);
        return false;
    }
    const nmf_ast_value_t *hash = attribute(root, "base_sha256");
    if (!hash || hash->kind != NMF_VALUE_STRING || hash->as.text.size != 64) {
        fail_at(p, hash ? hash->span : p->lex.span, "An anchored document needs a 64-digit base_sha256");
        return false;
    }
    for (size_t i = 0; i < 64; i++)
        if (!nmf_ascii_hex(hash->as.text.data[i])) {
            fail_at(p, hash->span, "base_sha256 must be hexadecimal");
            return false;
        }
    root->kind = NMF_ROOT_EXACT_DOCUMENT;
    return records(p, 0, true, false, NULL, NULL, &root->as.document.records, &root->as.document.record_count);
}

static bool script(parser_t *p, nmf_ast_root_t *root)
{
    const nmf_ast_attribute_t *other = foreign(root, ON_SCRIPT);
    if (other) {
        fail_at(p, other->name.span, "A script cannot have the attribute '%s'", other->name.text.data);
        return false;
    }
    const nmf_ast_value_t *anchor = attribute(root, "file_id"),
                           *hash = attribute(root, "base_sha256"),
                           *raw_name = attribute(root, "raw_name"),
                           *lift = attribute(root, "lift"),
                           *control_lift = attribute(root, "control_lift"),
                           *behavior_state = attribute(root, "behavior_state");
    /* A script without a file_id may still give the state it was saved
     * with, which the compiler then gives it. */
    bool anchored = anchor || hash || raw_name || lift || control_lift;
    if (anchored && !root_anchor(p, root, "script"))
        return false;
    if (behavior_state && !saved_behavior_state(p, behavior_state))
        return false;
    if (lift && (lift->kind != NMF_VALUE_STRING ||
                 !nmf_text_is(lift->as.text, NMF_WIRE_LIFT))) {
        fail_at(p, lift->span, "Unknown wire lift format");
        return false;
    }
    if (control_lift && (control_lift->kind != NMF_VALUE_STRING ||
                         (!nmf_text_is(control_lift->as.text, NMF_IDENTITY_LIFT) &&
                          !nmf_text_is(control_lift->as.text, NMF_BRANCH_LIFT) &&
                          !nmf_text_is(control_lift->as.text, NMF_EVENTS_LIFT)))) {
        fail_at(p, control_lift->span, "Unknown control lift format");
        return false;
    }
    if (p->failed)
        return false;
    if (!structural_name(p, &root->name))
        return false;
    if (at_word(p, "on")) {
        fail(p, "Use 'for' to name the script host or omit it for a standalone script");
        return false;
    }
    bool hosted = word(p, "for");
    const nmf_ast_value_t *id = attribute(root, "id");
    const nmf_ast_value_t *persist = attribute(root, "persist");
    if (persist && (!hosted || anchored || id || persist->kind != NMF_VALUE_RECORD)) {
        fail_at(p, persist->span, "Expected persist on a hosted script with a saved interface");
        return false;
    }
    if (id && (!hosted || anchored || root->attribute_count != 1)) {
        fail_at(p, id->span, "Expected only id on a hosted script declaration");
        return false;
    }
    size_t begin = hosted ? p->lex.span.begin : root->name.span.end;
    uint64_t owner = 0;
    const nmf_ast_value_t *public_name = attribute(root, "name");
    if (public_name && (anchored || public_name->kind != NMF_VALUE_STRING ||
                        !public_name->as.text.size || has_nul(public_name->as.text))) {
        fail_at(p, public_name->span, "A public name requires an unanchored script and a nonempty string without NUL");
        return false;
    }
    if (hosted && !anchored) {
        root->as.script.host_identity = identity_ref(p);
        if (!root->as.script.host_identity)
            return false;
        /* Preserve the authored host for syntax and in-memory inspection.
         * Document linking replaces it with the resolved instance key. */
        const nmf_ast_value_t *host = root->as.script.host_identity;
        root->as.script.owner_symbol = (nmf_ast_name_t){.text = host->as.text, .span = host->span};
    } else if (hosted) {
        if (!need_word(p, "object") || !need(p, '(') || !need_word(p, "file_id") || !need(p, ':'))
            return false;
        nmf_span_t digits = p->lex.span;
        if (!integer(p, &owner) || !need(p, ')'))
            return false;
        if (!owner || owner > UINT32_MAX) {
            fail_at(p, digits, "Expected a nonzero 32-bit owner file ID");
            return false;
        }
    }
    nmf_ast_value_t *file_id = new_value(p, NMF_VALUE_UNSIGNED, begin);
    if (!file_id)
        return false;
    file_id->as.unsigned_integer = owner;
    root->as.script.owner = file_id;
    if ((persist || id) && p->lex.kind != '{') {
        fail_at(p, (id ? id : persist)->span, "A script with an id requires an explicit body");
        return false;
    }
    if (anchored) {
        root->kind = NMF_ROOT_EXACT_SCRIPT;
        return records(p, 0, false, lift != NULL, control_lift, root,
                       &root->as.script.records, &root->as.script.record_count);
    }
    if (take(p, '=')) {
        root->kind = NMF_ROOT_INSTANCE;
        root->as.script.type = type_name(p);
        if (p->lex.kind == '<') {
            p->extensions = true;
            root->type_args = type_list(p, false, 0);
        }
        if (p->lex.kind == '(')
            root->as.script.arguments = type_arguments(p, NULL);
        need(p, ';');
    } else {
        root->kind = NMF_ROOT_SCRIPT;
        p->hosted = hosted;
        p->persistent = persist != NULL;
        p->identified = id != NULL;
        root->as.script.items = items(p, 0, BODY_GRAPH);
        p->persistent = false;
        p->identified = false;
        p->hosted = false;
    }
    return true;
}

/* block Name { slots and implementation }  or  extern block Name { slots },
 * nested `depth` graphs deep. */
static bool block_declaration(parser_t *p, nmf_ast_root_t *root, bool external, unsigned depth)
{
    const nmf_ast_attribute_t *other = foreign(root, ON_BLOCK);
    if (other) {
        fail_at(p, other->name.span, "A block cannot have the attribute '%s'", other->name.text.data);
        return false;
    }
    root->kind = NMF_ROOT_BLOCK;
    root->as.block.external = external;
    if (!structural_name(p, &root->name))
        return false;
    if (!external)
        type_params(p, root);
    if (p->lex.kind == '(')
        parameters(p, root);
    if (!external && !root->flat && at_word(p, "implements")) {
        p->extensions = true;
        advance(p);
        value_type(p, &root->as.block.implements);
    }
    constraints(p, root);
    p->external = external;
    bool outer_flat = p->flat;
    p->flat = root->flat;
    root->as.block.items = items(p, depth, BODY_GRAPH);
    p->flat = outer_flat;
    p->external = false;
    if (external)
        slots_only(p, root->as.block.items, "An extern block declares");
    return !p->failed;
}

/* extern type Name;  or  extern type Name = enum { "Name": N, ... }, the
 * same with flags, or struct { name: Type, ... }. */
static bool type_declaration(parser_t *p, nmf_ast_root_t *root)
{
    const nmf_ast_attribute_t *other = foreign(root, ON_TYPE);
    if (other) {
        fail_at(p, other->name.span, "A type cannot have the attribute '%s'", other->name.text.data);
        return false;
    }
    const nmf_ast_value_t *host_type = attribute(root, "host_type");
    if (host_type) {
        if (host_type->kind != NMF_VALUE_STRING || !host_type->as.text.size || has_nul(host_type->as.text)) {
            fail_at(p, host_type->span, "host_type must be a nonempty string without NUL");
            return false;
        }
        if (root->attribute_count > 1) {
            fail_at(p, root->attributes[0].name.span,
                    "A host_type declaration takes no native type attributes");
            return false;
        }
        p->extensions = true;
    }
    root->kind = NMF_ROOT_TYPE;
    if (!structural_name(p, &root->name))
        return false;
    if (take(p, '=')) {
        if (host_type) {
            fail(p, "A host_type declaration has no enum, flags or struct body");
            return false;
        }
        nmf_type_body_t body = word(p, "enum")    ? NMF_TYPE_BODY_ENUM
                               : word(p, "flags")  ? NMF_TYPE_BODY_FLAGS
                               : word(p, "struct") ? NMF_TYPE_BODY_STRUCT
                                                   : NMF_TYPE_BODY_PLAIN;
        if (body == NMF_TYPE_BODY_PLAIN) {
            fail(p, "A type's body is enum { ... }, flags { ... } or struct { ... }; a type "
                    "without one is written 'extern type Name;'");
            return false;
        }
        struct {
            nmf_ast_member_t *items;
            size_t count, capacity;
        } list = {0};
        need(p, '{');
        while (!p->failed && p->lex.kind != '}') {
            nmf_ast_member_t m = {0};
            if (!member_name(p, body, &m.name) || !need(p, ':'))
                break;
            if (body == NMF_TYPE_BODY_STRUCT)
                qualified_type(p, &m.type);
            else
                m.value = field_expression(p, 0);
            if (p->failed)
                break;
            PUSH(p, list, m);
            if (!take(p, ','))
                break;
        }
        need(p, '}');
        root->as.type.body = body;
        root->as.type.members = list.items;
        root->as.type.member_count = list.count;
    }
    need(p, ';');
    return !p->failed;
}

/* extern operation Name { (Type, Type) -> Type; (Type) -> Type; () -> Type; },
 * the functions the original registers for it. */
static bool operation_declaration(parser_t *p, nmf_ast_root_t *root)
{
    const nmf_ast_attribute_t *other = foreign(root, ON_OPERATION);
    if (other) {
        fail_at(p, other->name.span, "An operation cannot have the attribute '%s'",
                other->name.text.data);
        return false;
    }
    root->kind = NMF_ROOT_OPERATION;
    if (!structural_name(p, &root->name))
        return false;
    struct {
        nmf_ast_function_t *items;
        size_t count, capacity;
    } list = {0};
    need(p, '{');
    while (!p->failed && p->lex.kind != '}') {
        nmf_ast_function_t f = function(p);
        need(p, ';');
        if (p->failed)
            break;
        PUSH(p, list, f);
    }
    need(p, '}');
    root->as.operation.functions = list.items;
    root->as.operation.function_count = list.count;
    return !p->failed;
}

/* operation Name { (p: Type, ...) -> Type = expression; ... } */
static bool operation_definition(parser_t *p, nmf_ast_root_t *root)
{
    if (root->attribute_count) {
        const nmf_ast_attribute_t *a = &root->attributes[0];
        fail_at(p, a->name.span, "A source operation cannot have the attribute '%s'",
                a->name.text.data);
        return false;
    }
    root->kind = NMF_ROOT_OPERATION_DEFINITION;
    if (!structural_name(p, &root->name))
        return false;
    type_params(p, root);
    constraints(p, root);
    if (!need(p, '{'))
        return false;
    if (p->lex.kind == '}') {
        fail(p, "A source operation needs at least one overload");
        return false;
    }
    struct {
        nmf_ast_overload_t *items;
        size_t count, capacity;
    } overloads = {0};
    while (!p->failed && p->lex.kind != '}') {
        size_t begin = p->lex.span.begin;
        struct {
            nmf_ast_formal_t *items;
            size_t count, capacity;
        } parameters = {0};
        if (!need(p, '('))
            break;
        while (!p->failed && p->lex.kind != ')') {
            nmf_ast_formal_t parameter = {0};
            if (!identifier(p, &parameter.name) || !need(p, ':') ||
                !value_type(p, &parameter.type))
                break;
            PUSH(p, parameters, parameter);
            if (!take(p, ','))
                break;
        }
        nmf_ast_overload_t overload = {.parameters = parameters.items,
                                       .parameter_count = parameters.count};
        if (!need(p, ')') || !arrow(p) ||
            !value_type(p, &overload.result) || !need(p, '='))
            break;
        overload.body = selector(p, 0);
        if (!need(p, ';'))
            break;
        overload.span = span_from(p, begin);
        PUSH(p, overloads, overload);
    }
    need(p, '}');
    root->as.operation_definition.overloads = overloads.items;
    root->as.operation_definition.count = overloads.count;
    return !p->failed;
}

/* @[host_operation: "..."] extern operation Name { (p: Type, ...) -> Type; ... } */
static bool host_operation_declaration(parser_t *p, nmf_ast_root_t *root)
{
    const nmf_ast_attribute_t *other = foreign(root, ON_HOST_OP);
    if (other) {
        fail_at(p, other->name.span, "A host operation cannot have the attribute '%s'",
                other->name.text.data);
        return false;
    }
    const nmf_ast_value_t *ho = attribute(root, "host_operation");
    if (!ho || ho->kind != NMF_VALUE_STRING || !ho->as.text.size || has_nul(ho->as.text)) {
        fail_at(p, ho ? ho->span : root->span,
                "host_operation must be a nonempty string without NUL");
        return false;
    }
    p->extensions = true;
    root->kind = NMF_ROOT_OPERATION_DEFINITION;
    root->as.operation_definition.external = true;
    if (!structural_name(p, &root->name) || !need(p, '{'))
        return false;
    if (p->lex.kind == '}') {
        fail(p, "A host operation needs at least one signature");
        return false;
    }
    struct {
        nmf_ast_overload_t *items;
        size_t count, capacity;
    } overloads = {0};
    while (!p->failed && p->lex.kind != '}') {
        size_t begin = p->lex.span.begin;
        struct {
            nmf_ast_formal_t *items;
            size_t count, capacity;
        } parameters = {0};
        if (!need(p, '('))
            break;
        while (!p->failed && p->lex.kind != ')') {
            nmf_ast_formal_t parameter = {0};
            if (!identifier(p, &parameter.name) || !need(p, ':') ||
                !value_type(p, &parameter.type))
                break;
            PUSH(p, parameters, parameter);
            if (!take(p, ','))
                break;
        }
        nmf_ast_overload_t overload = {.parameters = parameters.items,
                                       .parameter_count = parameters.count};
        if (!need(p, ')') || !arrow(p) || !value_type(p, &overload.result) || !need(p, ';'))
            break;
        overload.span = span_from(p, begin);
        PUSH(p, overloads, overload);
    }
    need(p, '}');
    root->as.operation_definition.overloads = overloads.items;
    root->as.operation_definition.count = overloads.count;
    return !p->failed;
}

/* @[host_action: "..."] extern action Name(...) -> Type rejects; */
static bool extern_action_declaration(parser_t *p, nmf_ast_root_t *root)
{
    const nmf_ast_attribute_t *other = foreign(root, ON_ACTION);
    if (other) {
        fail_at(p, other->name.span, "An extern action cannot have the attribute '%s'",
                other->name.text.data);
        return false;
    }
    const nmf_ast_value_t *ha = attribute(root, "host_action");
    if (!ha) {
        fail(p, "An extern action requires @[host_action: \"...\"]");
        return false;
    }
    if (ha->kind != NMF_VALUE_STRING || !ha->as.text.size || has_nul(ha->as.text)) {
        fail_at(p, ha->span, "host_action must be a nonempty string without NUL");
        return false;
    }
    p->extensions = true;
    root->kind = NMF_ROOT_ACTION;
    root->as.block.external = true;
    if (!identifier(p, &root->name))
        return false;
    parameters(p, root);
    if (at_arrow(p) && arrow(p))
        value_type(p, &root->as.block.result);
    root->as.block.rejects = word(p, "rejects");
    need(p, ';');
    return !p->failed;
}

/* A declaration inside a graph: attributes, then block, extern block,
 * extern type or extern operation. */
#include "contracts_parse.inc"

static bool definition_in_place(parser_t *p, nmf_ast_root_t *out, unsigned depth)
{
    size_t start = p->lex.span.begin;
    if (!attributes(p, out, false))
        return false;
    bool external = word(p, "extern"), ok;
    if (external && word(p, "type"))
        ok = type_declaration(p, out);
    else if (external && word(p, "operation"))
        ok = operation_declaration(p, out);
    else if (word(p, "block"))
        ok = block_declaration(p, out, external, depth);
    else {
        fail_at(p, span_from(p, start),
                "Only a block, a type or an operation declared inside a graph can have "
                "attributes");
        return false;
    }
    out->span = span_from(p, start);
    out->origin = p->source;
    return ok;
}

static bool root(parser_t *p, nmf_ast_root_t *out)
{
    size_t start = p->lex.span.begin;
    bool annotated = p->lex.kind == '@';
    if (annotated && !attributes(p, out, false))
        return false;
    out->exported = word(p, "export");
    if (out->exported && (at_word(p, "document") || at_word(p, "overlay") ||
                          at_word(p, "import") || at_word(p, "mount"))) {
        fail(p, "Only a definition or named instance can be exported");
        return false;
    }
    if (word(p, "extern")) {
        if (word(p, "class"))
            return authored_object(p, out, NMF_ROOT_CLASS);
        if (word(p, "block"))
            return block_declaration(p, out, true, 0);
        if (word(p, "type"))
            return type_declaration(p, out);
        if (word(p, "operation"))
            return attribute(out, "host_operation") ? host_operation_declaration(p, out)
                                                    : operation_declaration(p, out);
        if (word(p, "action"))
            return extern_action_declaration(p, out);
        if (annotated)
            fail_at(p, span_from(p, start), "An extern declaration cannot have attributes");
        out->kind = NMF_ROOT_EXTERN;
        out->as.item = allocate(p, sizeof(*out->as.item));
        if (out->as.item)
            external(p, out->as.item);
        return true;
    }
    if (at_word(p, "schema") || at_word(p, "record") || at_word(p, "action") || at_word(p, "interface"))
        return contract_declaration(p, out);
    if (word(p, "inline")) {
        out->flat = true;
        return need_word(p, "block") && block_declaration(p, out, false, 0);
    }
    if (word(p, "bundle")) {
        out->kind = NMF_ROOT_BUNDLE;
        if (!identifier(p, &out->name))
            return false;
        out->as.bundle = dependencies(p, false);
        return !p->failed;
    }
    if (word(p, "saved"))
        return saved_declaration(p, out);
    bool mount = word(p, "mount");
    if (mount || word(p, "import")) {
        if (annotated) {
            fail_at(p, span_from(p, start), "An import cannot have attributes");
            return false;
        }
        /* A file by its path; a library by its name. */
        nmf_ast_name_t path_text = {0};
        out->kind = NMF_ROOT_IMPORT;
        out->as.import.library = p->lex.kind == NMF_TOKEN_IDENTIFIER;
        if (out->as.import.library)
            identifier(p, &path_text);
        else
            string(p, &path_text);
        out->as.import.path = path_text.text;
        out->as.import.path_span = path_text.span;
        out->as.import.mount = mount;
        if (!p->failed) {
            const char *s = path_text.text.data;
            size_t n = path_text.text.size;
            if (mount && out->as.import.library)
                fail_at(p, path_text.span, "mount requires a local file");
            else if (!out->as.import.library &&
                     (has_nul(path_text.text) || strpbrk(s, "\\:") || n < 7 ||
                      (strncmp(s, "./", 2) && strncmp(s, "../", 3)) || strcmp(s + n - 4, ".nmf")))
                fail_at(p, path_text.span, "Expected a relative .nmf file starting with ./ or ../");
        }
        if (out->as.import.library && !p->failed && !at_word(p, "as")) {
            fail(p, "Expected 'as' after the name of a library; a file is imported by "
                    "its path in quotes, 'import \"path\" as Alias;'");
            return false;
        }
        need_word(p, "as");
        identifier(p, &out->name);
        need(p, ';');
        return true;
    }
    if (word(p, "const")) {
        if (annotated) {
            fail_at(p, span_from(p, start), "A constant cannot have attributes");
            return false;
        }
        constant(p, out);
        return true;
    }
    if (word(p, "overlay")) {
        const nmf_ast_attribute_t *other = foreign(out, ON_OVERLAY);
        if (other) {
            fail_at(p, other->name.span, "An overlay cannot have the attribute '%s'", other->name.text.data);
            return false;
        }
        const nmf_ast_value_t *hash = attribute(out, "base_sha256");
        if (hash) {
            if (hash->kind != NMF_VALUE_STRING || hash->as.text.size != 64)
                fail_at(p, hash->span, "An overlay base_sha256 must be a 64-digit hexadecimal string");
            else
                for (size_t i = 0; i < 64; ++i)
                    if (!nmf_ascii_hex(hash->as.text.data[i]))
                        fail_at(p, hash->span, "base_sha256 must be hexadecimal");
            if (p->failed)
                return false;
        }
        if (!identifier(p, &out->name) || !need_word(p, "for"))
            return false;
        nmf_ast_expr_t *subject = selector(p, 0);
        if (subject && subject->kind == NMF_EXPR_PATH &&
            !subject->as.path.name.quoted && (nmf_text_is(subject->as.path.name.text, "object") ||
                                             nmf_text_is(subject->as.path.name.text, "manager") ||
                                             nmf_text_is(subject->as.path.name.text, "document"))) {
            return object_overlay(p, out, subject);
        }
        out->kind = NMF_ROOT_OVERLAY;
        out->as.overlay.selector = subject;
        out->as.overlay.items = items(p, 0, BODY_GRAPH);
        return true;
    }
    if (at_word(p, "variant") || at_word(p, "refine"))
        return value_declaration(p, out);
    if (word(p, "script"))
        return script(p, out);
    if (word(p, "object"))
        return object_declaration(p, out);
    if (word(p, "document"))
        return document_declaration(p, out);
    if (word(p, "block"))
        return block_declaration(p, out, false, 0);
    if (word(p, "operation"))
        return operation_definition(p, out);
    fail_found(p, "Expected a declaration but found %s");
    return false;
}

nmf_ast_t *nmf_syntax_parse(nmf_source_t source, nmf_diagnostics_t *diagnostics, bool physical_routes)
{
    nmf_arena_t arena = {0};
    nmf_ast_t *ast = nmf_arena_alloc(&arena, sizeof(*ast));
    nmf_text_t text = nmf_arena_text(&arena, source.text, source.size);
    const char *path = source.path ? nmf_arena_text(&arena, source.path, strlen(source.path)).data
                                   : NULL;
    if (!ast || !text.data || (source.path && !path)) {
        nmf_diagnostics_add(diagnostics, NMF_DIAGNOSTIC_MEMORY, NULL, (nmf_span_t){0}, "Out of memory");
        nmf_arena_release(&arena);
        return NULL;
    }
    /* The tree keeps its own copy of the text so that spans stay meaningful. */
    ast->physical_routes = physical_routes;
    ast->source = (nmf_source_t){path, text.data, text.size};
    parser_t p = {.tree = ast, .source = &ast->source, .arena = &arena, .diagnostics = diagnostics};
    p.resource_tail = &ast->resources;
    nmf_lexer_start(&p.lex, ast->source);
    if (!nmf_literal_valid_utf8(text))
        fail(&p, "Expected a UTF-8 source file");
    if (p.lex.error)
        fail(&p, p.lex.error);
    struct {
        nmf_ast_root_t **items;
        size_t count, capacity;
    } roots = {0};
    while (!p.failed && p.lex.kind != NMF_TOKEN_END) {
        size_t begin = p.lex.span.begin;
        nmf_ast_root_t *declaration = allocate(&p, sizeof(*declaration));
        if (!declaration || !root(&p, declaration))
            break;
        if (declaration->kind == NMF_ROOT_IMPORT &&
            !declaration->as.import.mount && roots.count) {
            const nmf_ast_root_t *last = roots.items[roots.count - 1];
            if (last->kind != NMF_ROOT_IMPORT || last->as.import.mount)
                fail_at(&p, span_from(&p, begin), "Imports must precede other declarations");
        }
        declaration->span = span_from(&p, begin);
        declaration->origin = p.source;
        PUSH(&p, roots, declaration);
    }
    if (!p.failed) {
        const nmf_ast_root_t *saved = NULL;
        bool document = false;
        for (size_t i = 0; i < roots.count; ++i) {
            const nmf_ast_root_t *r = roots.items[i];
            document |= r->kind == NMF_ROOT_DOCUMENT;
            if (r->kind == NMF_ROOT_SAVED)
                saved = r;
            if (r->exported && (r->kind == NMF_ROOT_EXACT_SCRIPT || r->kind == NMF_ROOT_EXACT_OBJECT))
                fail_at(&p, r->span, "An anchored assertion cannot be exported");
        }
        if (saved && document)
            fail_at(&p, saved->span, "saved belongs in a module without document");
    }
    if (!p.failed && p.lex.saw_comments)
        nmf_trivia_collect(ast, &arena);
    if (p.failed || arena.failed) {
        if (!p.failed)
            nmf_diagnostics_add(diagnostics, NMF_DIAGNOSTIC_MEMORY, NULL, (nmf_span_t){0},
                                 "Out of memory");
        nmf_arena_release(&arena);
        return NULL;
    }
    ast->extensions = p.extensions;
    ast->roots = roots.items;
    ast->root_count = roots.count;
    ast->arena = arena;
    return ast;
}


const nmf_ast_expr_t *nmf_syntax_parse_expression(nmf_arena_t *arena, const char *text, size_t size,
                                                  nmf_diagnostics_t *diagnostics)
{
    nmf_ast_t syntax = {0};
    parser_t p = {.tree = &syntax, .arena = arena, .diagnostics = diagnostics};
    nmf_lexer_start(&p.lex, (nmf_source_t){NULL, text, size});
    if (p.lex.error)
        fail(&p, p.lex.error);
    const nmf_ast_expr_t *e = p.failed ? NULL : selector(&p, 0);
    if (!p.failed && p.lex.kind != NMF_TOKEN_END)
        fail_found(&p, "Expected the end of the expression but found %s");
    if (!p.failed && arena->failed)
        nmf_diagnostics_add(diagnostics, NMF_DIAGNOSTIC_MEMORY, NULL, (nmf_span_t){0},
                            "Out of memory");
    return p.failed || arena->failed ? NULL : e;
}

void nmf_ast_destroy(nmf_ast_t *ast)
{
    if (!ast)
        return;
    nmf_arena_t arena = ast->arena;
    nmf_arena_release(&arena);
}
