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
    const nmf_source_t *source; /* Stable source identity for AST spans. */
    nmf_lexer_t lex;
    nmf_arena_t *arena;
    nmf_diagnostics_t *diagnostics;
    size_t previous_end; /* End of the last consumed token. */
    unsigned field_depth;
    size_t anonymous_handlers; /* Numbers flow items in order (flow@1, ...), so formatting keeps them stable. */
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
        "for",       "let",      "update",   "if",      "else",   "case",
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

/* An unsigned 32-bit field value. */
static bool integer(parser_t *p, uint64_t *out)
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
    for (; i < size && n <= UINT32_MAX; i++)
        n = n * base + (nmf_ascii_digit(s[i]) ? (unsigned)(s[i] - '0')
                                              : (unsigned)(nmf_ascii_lower(s[i]) - 'a') + 10);
    if (n > UINT32_MAX) {
        fail(p, "Integer does not fit a 32-bit field");
        return false;
    }
    *out = n;
    advance(p);
    return true;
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
static nmf_ast_value_t *integer_value(parser_t *p, bool negative, size_t begin)
{
    nmf_span_t digits = p->lex.span;
    uint64_t n;
    if (!integer(p, &n))
        return NULL;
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
        return integer_value(p, negative, begin);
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
    if (v)
        v->as.real = negative ? -x : x;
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

static nmf_ast_expr_t *selector(parser_t *p, unsigned depth);

/* Keep the literal representation for saved records, including nested
 * arrays. An expression is evaluated later in the declaration's scope. */
static nmf_ast_value_t *as_field(parser_t *p, nmf_ast_expr_t *e)
{
    if (!e || p->failed)
        return NULL;
    if (e->kind == NMF_EXPR_VALUE)
        return e->as.value;
    if (e->kind == NMF_EXPR_LIST) {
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
    nmf_ast_value_t *v = as_field(p, selector(p, 0));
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

static nmf_ast_value_t *record_value(parser_t *p, unsigned depth, size_t begin)
{
    nmf_set_t keys = {.arena = p->arena, .same = nmf_set_same_text};
    struct {
        nmf_ast_field_t *items;
        size_t count, capacity;
    } fields = {0};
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
        if (!take(p, ','))
            break;
    }
    if (!need(p, '}'))
        return NULL;
    nmf_ast_value_t *v = new_value(p, NMF_VALUE_RECORD, begin);
    if (v) {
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
        return integer_value(p, false, begin);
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

/* Arguments up to the closing parenthesis, which is left for the caller. */
static nmf_ast_arguments_t arguments(parser_t *p, unsigned depth)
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
        } else
            argument.value = selector(p, depth);
        if (take(p, ':')) {
            const nmf_ast_expr_t *key = argument.value;
            if (key && !simple_key)
                fail_at(p, key->span, "An argument's key is a name or a quoted name");
            argument.key = argument.value;
            argument.value = selector(p, depth);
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

/* A name followed by calls, indices and members. */
static nmf_ast_expr_t *path(parser_t *p, unsigned depth, nmf_ast_name_t name, nmf_ast_expr_t *base,
                            bool port_lanes)
{
    struct {
        nmf_ast_postfix_t *items;
        size_t count, capacity;
    } chain = {0};
    bool called = false;
    if (base && base->kind == NMF_EXPR_PATH) {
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
        if (take(p, '(')) {
            if (called) {
                fail(p, "A path can contain only one call");
                break;
            }
            called = true;
            step.kind = NMF_POSTFIX_CALL;
            step.as.call = arguments(p, depth + 1);
            need(p, ')');
        } else if (take(p, '[')) {
            step.kind = NMF_POSTFIX_INDEX;
            if (!port_lanes && p->lex.kind != NMF_TOKEN_INTEGER) {
                fail(p, "Expected a nonnegative integer field index");
                break;
            }
            step.as.index = selector(p, depth + 1);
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
        e->as.path.name = name;
        e->as.path.base = base;
        e->as.path.postfix = chain.items;
        e->as.path.count = chain.count;
    }
    return e;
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
    if (kind == '!' || kind == '+' || kind == '-') {
        if (kind == '-') {
            /* A minus sign before a number belongs to the literal. Trivia
             * is not significant; parentheses distinguish unary minus. */
            nmf_lexer_t ahead = p->lex;
            nmf_lexer_next(&ahead);
            if (ahead.kind == NMF_TOKEN_INTEGER || ahead.kind == NMF_TOKEN_REAL ||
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
    if (kind == NMF_TOKEN_INTEGER || kind == NMF_TOKEN_REAL || kind == NMF_TOKEN_TIME ||
        kind == NMF_TOKEN_ANGLE || kind == '{' || at_word(p, "true") || at_word(p, "false") || at_word(p, "none") || tagged_prefix(p))
        return value_expr(p, value(p, 0));
    if (kind != NMF_TOKEN_IDENTIFIER && kind != NMF_TOKEN_STRING) {
        fail_found(p, "Expected an expression but found %s");
        return NULL;
    }
    nmf_ast_name_t name = {0};
    if (kind == NMF_TOKEN_STRING) {
        bool have = string(p, &name);
        /* A quoted name is a path when a member or a call follows it, as a
         * bare one is; otherwise it is a string. */
        if (p->lex.kind != '.' && p->lex.kind != '(') {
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
    if (!need(p, '-'))
        return false;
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
    if (left && !p->failed && (p->lex.kind == '.' || p->lex.kind == '[' || p->lex.kind == '(')) {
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
        !nmf_text_is(type->segments[0].text, "prototype") || !take(p, '<'))
        return NULL;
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

static nmf_ast_range_t range(parser_t *p)
{
    nmf_ast_range_t r = {.start = selector(p, 0)};
    r.inclusive = p->lex.kind == NMF_TOKEN_RANGE_INCLUSIVE;
    if (!take(p, NMF_TOKEN_RANGE) && !take(p, NMF_TOKEN_RANGE_INCLUSIVE))
        fail_found(p, "Expected '..' or '..=' but found %s");
    r.end = selector(p, 0);
    /* Only a word after a complete end expression introduces the stride. */
    if (word(p, "step"))
        r.step = selector(p, 0);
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
    if (delimiter.kind == ',') {
        fail_at(p, delimiter.span, "A pulse list or edge event cannot have a trailing comma");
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
    return selector(p, 0);
}

/* The `then` clauses after an emit or an assignment, and the `;` that ends
 * it unless a block ends it. */
/* A statement a `then` may follow starts a child node: `emit x.in[k]`, or
 * a plain assignment that a node makes, named with `via` or read from its
 * pins; which node it is, is the checker's to say. */
static bool starts_child(const nmf_ast_stmt_t *s)
{
    if (s->kind == NMF_STMT_ASSIGN)
        return !s->as.assign.compound;
    const nmf_ast_expr_t *e = s->kind == NMF_STMT_EMIT ? s->as.emit : NULL;
    return e && e->kind == NMF_EXPR_PATH && e->as.path.count &&
           e->as.path.postfix[e->as.path.count - 1].kind == NMF_POSTFIX_PORT && pulse_path(e, "in");
}

/* The name an assignment writes: `x`, or a path `graph.x` to another
 * graph's Local, whose names the target joins by dots. */
static bool assigned_path(parser_t *p, const nmf_ast_expr_t *head, nmf_ast_stmt_t *s)
{
    if (head->kind != NMF_EXPR_PATH || head->as.path.base)
        return false;
    nmf_buffer_t joined = {0};
    if (head->as.path.count && memchr(head->as.path.name.text.data, '.', head->as.path.name.text.size)) {
        fail_at(p, head->as.path.name.span, "A qualified target segment cannot contain '.'");
        return false;
    }
    nmf_append(&joined, head->as.path.name.text.data, head->as.path.name.text.size);
    for (size_t i = 0; i < head->as.path.count; i++) {
        if (head->as.path.postfix[i].kind != NMF_POSTFIX_MEMBER) {
            free(joined.data);
            return false;
        }
        nmf_ast_name_t part = head->as.path.postfix[i].as.member;
        if (memchr(part.text.data, '.', part.text.size)) {
            free(joined.data);
            fail_at(p, part.span, "A qualified target segment cannot contain '.'");
            return false;
        }
        nmf_printf(&joined, ".%.*s", (int)part.text.size, part.text.data);
    }
    s->as.assign.name = head->as.path.name;
    s->as.assign.name.span = head->span;
    s->as.assign.qualified = head->as.path.count > 0;
    if (s->as.assign.qualified)
        s->as.assign.name.text = joined.failed ? (nmf_text_t){0}
                                               : nmf_arena_text(p->arena, joined.data, joined.size);
    bool failed = joined.failed;
    free(joined.data);
    if (failed || (s->as.assign.qualified && !s->as.assign.name.text.data)) {
        out_of_memory(p);
        return false;
    }
    return s->as.assign.name.text.data != NULL;
}
/* What follows `let` when a node makes the value: `x = value via node`
 * names that node's output x. A plain let is the handler's own. */
static void node_let(parser_t *p, nmf_ast_stmt_t *s, nmf_ast_name_t name, nmf_ast_name_t type,
                     nmf_ast_expr_t *value)
{
    s->kind = NMF_STMT_ASSIGN;
    s->as.assign.name = name;
    s->as.assign.declares = true;
    s->as.assign.value = value;
    if (type.text.data)
        fail_at(p, type.span, "A let a node makes has the type of the node's output");
    else if (nmf_text_is(name.text, "_"))
        fail_at(p, name.span, "A let a node makes names the node's output");
}
static void thens(parser_t *p, nmf_ast_stmt_t *s, unsigned depth)
{
    enum { CHAIN_DEPTH = 512 };
    unsigned chain = 0;
    for (;;) {
        struct {
            nmf_ast_then_t *items;
            size_t count, capacity;
        } list = {0};
        bool ended = false, single = false;
        nmf_ast_stmt_t *next = NULL;
        if (at_word(p, "then") && !starts_child(s)) {
            fail(p, "then follows a statement that starts a child node: emit x.in[k] or an assignment a node makes");
            return;
        }
        while (!p->failed && !ended) {
            size_t begin = p->lex.span.begin;
            if (!word(p, "then"))
                break;
            nmf_ast_then_t t = {0};
            /* One clause follows the node's only output; clauses naming outputs
             * follow several. The two do not mix. */
            bool named = at_word(p, "out");
            if (list.count && (single || !named)) {
                fail_at(p, (nmf_span_t){begin, p->lex.span.end},
                        "then without an output follows the node's only output, so it is its only clause");
                break;
            }
            single = !named;
            if (word(p, "out")) {
                need(p, '[');
                t.port = selector(p, 0);
                need(p, ']');
            }
            if (t.port || p->lex.kind == '{')
                t.body = block(p, depth + 1);
            else {
                if (++chain > CHAIN_DEPTH) {
                    fail(p, "Statements are nested too deeply");
                    break;
                }
                /* `then x.in[k]`, `then x = value via node` or `then let x
                 * = value via node`: the clauses after it are that
                 * statement's. */
                nmf_ast_stmt_t inner = {.kind = NMF_STMT_EMIT};
                size_t at = p->lex.span.begin;
                bool names = word(p, "let");
                nmf_ast_name_t output = {0}, type = {0};
                nmf_ast_expr_t *head = NULL;
                if (!names)
                    head = selector(p, 0);
                else if (binding_name(p, &output) && take(p, ':'))
                    single_type(p, &type);
                if (names) {
                    need(p, '=');
                    nmf_ast_expr_t *value = selector(p, 0);
                    if (!p->failed)
                        node_let(p, &inner, output, type, value);
                    if (word(p, "via"))
                        inner.as.assign.via = selector(p, 0);
                } else if (!p->failed && p->lex.kind == '=') {
                    inner.kind = NMF_STMT_ASSIGN;
                    if (head->kind == NMF_EXPR_VALUE && head->as.value->kind == NMF_VALUE_STRING) {
                        if (!head->as.value->as.text.size || has_nul(head->as.value->as.text))
                            fail_at(p, head->span, "A name cannot be empty or contain NUL");
                        else
                            inner.as.assign.name = (nmf_ast_name_t){
                                .text = head->as.value->as.text, .span = head->span, .quoted = true};
                    } else if (!assigned_path(p, head, &inner) && !p->failed)
                        fail_at(p, head->span, "Expected a name to assign after then");
                    advance(p);
                    inner.as.assign.value = selector(p, 0);
                    if (!p->failed && inner.as.assign.qualified && !at_word(p, "via"))
                        fail(p, "Only a via assignment writes another graph's Local");
                    else if (word(p, "via"))
                        inner.as.assign.via = selector(p, 0);
                } else {
                    inner.as.emit = head;
                    inner.loops = word(p, "loops");
                }
                /* A chain ends in any pulse input; only a link that starts a
                 * child continues it. */
                if (!p->failed && (inner.kind == NMF_STMT_ASSIGN ? !starts_child(&inner) : !pulse_path(head, "in")))
                    fail_at(p, head->span, "Expected a pulse input or an assignment a node makes after then");
                nmf_ast_stmt_t *one = allocate(p, sizeof(*one)), **items = allocate(p, sizeof(*items));
                if (one && items) {
                    *one = inner;
                    one->span = span_from(p, at);
                    items[0] = one;
                    t.body = (nmf_ast_block_t){.items = items, .count = 1};
                    next = one;
                }
                t.chained = ended = true;
            }
            t.span = span_from(p, begin);
            PUSH(p, list, t);
        }
        s->thens = list.items;
        s->then_count = list.count;
        if (next && !p->failed) {
            s = next;
            continue;
        }
        if (!list.count)
            need(p, ';');
        return;
    }
}
static nmf_ast_stmt_t *statement(parser_t *p, unsigned depth)
{
    if (depth > BLOCK_DEPTH) {
        fail(p, "Statements are nested too deeply");
        return NULL;
    }
    size_t begin = p->lex.span.begin;
    nmf_ast_stmt_t s = {0};
    if (word(p, "if")) {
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
            s.as.if_let.value = selector(p, 0);
            then = &s.as.if_let.then;
            otherwise = &s.as.if_let.otherwise;
            has_else = &s.as.if_let.has_else;
        } else {
            /* The head ends where the block begins; parentheses around it are
             * an ordinary parenthesized expression. */
            s.kind = NMF_STMT_IF;
            s.as.branch.condition = head(p);
            if (word(p, "via"))
                s.as.branch.via = head(p);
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
        if (word(p, "via"))
            s.as.select.via = head(p);
        struct {
            nmf_ast_case_arm_t *items;
            size_t count, capacity;
        } arms = {0};
        need(p, '{');
        while (!p->failed && p->lex.kind != '}') {
            if (word(p, "default")) {
                need(p, ':');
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
            need(p, ':');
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
        s.as.loop.body = block(p, depth + 1);
    } else if (word(p, "emit")) {
        s.kind = NMF_STMT_EMIT;
        s.as.emit = selector(p, 0);
        if (!p->failed && !pulse_path(s.as.emit, "in"))
            fail_at(p, s.as.emit->span, "Expected a pulse output after emit");
        s.loops = word(p, "loops");
        thens(p, &s, depth);
    } else if (word(p, "call")) {
        s.kind = NMF_STMT_CALL;
        s.as.call = selector(p, 0);
        need(p, ';');
    } else if (word(p, "after")) {
        s.kind = NMF_STMT_AFTER;
        structural_name(p, &s.as.after.name);
        need(p, '(');
        s.as.after.arguments = arguments(p, 0);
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
        need(p, ';');
    } else if (word(p, "let")) {
        s.kind = NMF_STMT_LET;
        binding_name(p, &s.as.let.name);
        if (take(p, ':'))
            single_type(p, &s.as.let.type);
        need(p, '=');
        s.as.let.value = selector(p, 0);
        if (!p->failed && (at_word(p, "via") || at_word(p, "then"))) {
            nmf_ast_name_t name = s.as.let.name, type = s.as.let.type;
            nmf_ast_expr_t *value = s.as.let.value;
            memset(&s.as, 0, sizeof(s.as));
            node_let(p, &s, name, type, value);
            if (word(p, "via"))
                s.as.assign.via = selector(p, 0);
            thens(p, &s, depth);
        } else
            need(p, ';');
    } else {
        s.kind = NMF_STMT_ASSIGN;
        structural_name(p, &s.as.assign.name);
        if (!p->failed && p->lex.kind == '.') {
            /* `graph.x = value via node;` writes another graph's Local. */
            nmf_buffer_t joined = {0};
            if (memchr(s.as.assign.name.text.data, '.', s.as.assign.name.text.size))
                fail_at(p, s.as.assign.name.span, "A qualified target segment cannot contain '.'");
            nmf_append(&joined, s.as.assign.name.text.data, s.as.assign.name.text.size);
            while (!p->failed && take(p, '.')) {
                nmf_ast_name_t part = {0};
                if (!structural_name(p, &part))
                    break;
                if (memchr(part.text.data, '.', part.text.size)) {
                    fail_at(p, part.span, "A qualified target segment cannot contain '.'");
                    break;
                }
                nmf_printf(&joined, ".%.*s", (int)part.text.size, part.text.data);
            }
            if (!p->failed) {
                s.as.assign.name.text = joined.failed ? (nmf_text_t){0}
                                                      : nmf_arena_text(p->arena, joined.data, joined.size);
                if (joined.failed || !s.as.assign.name.text.data)
                    out_of_memory(p);
                s.as.assign.name.quoted = false;
                s.as.assign.name.span = span_from(p, begin);
                s.as.assign.qualified = true;
            }
            free(joined.data);
        }
        if (p->lex.kind == NMF_TOKEN_COMPOUND_ASSIGN) {
            s.as.assign.compound = *token_text(p);
            advance(p);
        } else
            need(p, '=');
        s.as.assign.value = selector(p, 0);
        if (at_word(p, "via") && s.as.assign.compound)
            fail(p, "A compound assignment cannot name a node with via");
        else if (s.as.assign.qualified && !at_word(p, "via"))
            fail(p, "Only a via assignment writes another graph's Local");
        else if (word(p, "via"))
            s.as.assign.via = selector(p, 0);
        thens(p, &s, depth);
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
    return at_word(p, "node") || at_word(p, "graph") || at_word(p, "link") ||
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

/* (name: value, ...) after the block an instance is made of. An instance
 * without arguments writes no parentheses. */
static nmf_ast_arguments_t type_arguments(parser_t *p, bool *present)
{
    if (!need(p, '('))
        return (nmf_ast_arguments_t){0};
    if (p->lex.kind == ')') {
        fail(p, "An instance without arguments is written without parentheses");
        return (nmf_ast_arguments_t){0};
    }
    nmf_ast_arguments_t list = arguments(p, 0);
    for (size_t i = 0; i < list.count && !p->failed; i++)
        if (!list.items[i].key)
            fail_at(p, list.items[i].value->span, "Block arguments are written 'name: value'");
    need(p, ')');
    *present = true;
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
        if (p->lex.kind == ')')
            fail(p, "Expected a function input type after ','");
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
static void connection(parser_t *p, nmf_ast_item_t *item)
{
    item->kind = NMF_ITEM_CONNECT;
    nmf_lexer_t ahead = p->lex;
    nmf_lexer_next(&ahead);
    const bool named = item->as.connect.file_id || ahead.kind == '=';
    if (named && (!structural_name(p, &item->as.connect.name) || !need(p, '=')))
        return;
    item->as.connect.from = selector(p, 0);
    arrow(p);
    item->as.connect.to = selector(p, 0);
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

/* The name a flow gets, `flow@N`, which no written handler name may take:
 * a handler of that name would collide with it, and an order could reach it. */
static bool unnamed_handler(nmf_text_t text)
{
    if (text.size < 6 || memcmp(text.data, "flow@", 5))
        return false;
    for (size_t i = 5; i < text.size; ++i)
        if (text.data[i] < '0' || text.data[i] > '9')
            return false;
    return true;
}

static void flow_item(parser_t *p, nmf_ast_item_t *item)
{
    item->kind = NMF_ITEM_HANDLER;
    nmf_buffer_t text = {0};
    nmf_printf(&text, "flow@%zu", ++p->anonymous_handlers);
    item->as.handler.anonymous = true;
    item->as.handler.name = (nmf_ast_name_t){.span = p->lex.span, .quoted = true};
    if (!text.failed)
        item->as.handler.name.text = nmf_arena_text(p->arena, text.data, text.size);
    free(text.data);
    if (!item->as.handler.name.text.data)
        out_of_memory(p);
    need(p, '(');
    item->as.handler.event = selector(p, 0);
    if (!p->failed && !event_shape(p, item->as.handler.event))
        fail_at(p, item->as.handler.event->span, "Expected an event or input pulse");
    need(p, ')');
    item->as.handler.body = block(p, 0);
}

static void handler_item(parser_t *p, nmf_ast_item_t *item)
{
    item->kind = NMF_ITEM_HANDLER;
    if (p->lex.kind == '(') {
        fail(p, "A handler needs a name; write 'flow (event) { ... }' for forwarding links");
        return;
    }
    structural_name(p, &item->as.handler.name);
    if (!p->failed && unnamed_handler(item->as.handler.name.text))
        fail_at(p, item->as.handler.name.span, "'%.*s' is the name of a flow",
                (int)item->as.handler.name.text.size, item->as.handler.name.text.data);
    need(p, '(');
    item->as.handler.event = selector(p, 0);
    if (!p->failed && !event_shape(p, item->as.handler.event))
        fail_at(p, item->as.handler.event->span, "Expected an event or input pulse");
    need(p, ')');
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
static bool port_attributes(parser_t *p, bool *saved_active, bool *disabled,
                            nmf_ast_name_t *raw_name, const nmf_ast_item_attributes_t **spelling);
static bool saved_port(parser_t *p, nmf_ast_item_t *item, bool saved_active, bool disabled);
static bool saved_behavior_state(parser_t *p, const nmf_ast_value_t *state);

/* Whether the token after the current one is the word `text`. */
static bool next_word(const parser_t *p, const char *text)
{
    nmf_lexer_t ahead = p->lex;
    nmf_lexer_next(&ahead);
    return nmf_lexer_is(&ahead, text);
}

/* Find the declaration before validating its attributes. Malformed lists
 * are left to the attribute parser. */
typedef enum item_annotation {
    ANNOTATION_DEFINITION, ANNOTATION_NODE, ANNOTATION_GRAPH, ANNOTATION_PORT, ANNOTATION_OTHER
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
    if (nmf_lexer_is(&ahead, "node"))
        return ANNOTATION_NODE;
    if (nmf_lexer_is(&ahead, "graph"))
        return ANNOTATION_GRAPH;
    if (nmf_lexer_is(&ahead, "in") || nmf_lexer_is(&ahead, "out") || nmf_lexer_is(&ahead, "pin") ||
        nmf_lexer_is(&ahead, "target"))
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
    } else {
        /* A quoted label may be empty; an identifier may not. */
        bool have = p->lex.kind == NMF_TOKEN_STRING ? string(p, &item->as.port.name)
                                                     : structural_name(p, &item->as.port.name);
        if (have && has_nul(item->as.port.name.text))
            fail_at(p, item->as.port.name.span, "A port name cannot contain NUL");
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
        /* An output may name, after its value, the parameters it writes; a
         * node's output in a with may also give its readers a name. */
        bool writes = lane == NMF_PORT_OUT, named = with_values && writes && at_word(p, "as");
        /* A slot given only its saved name needs nothing else, nor does a
         * pin or output a with gives only its type, which a via statement
         * then gives or writes. */
        bool labelled = p->lex.kind == ';' &&
                        (item->as.port.label.text.data ||
                         (with_values && !item->as.port.pulse && item->as.port.type.name.text.data));
        /* A value its type keeps as a state is written as a record. */
        if (!named && !labelled &&
            ((with_values && !(writes && at_arrow(p))) ? need(p, '=') : take(p, '=')))
            item->as.port.value = p->lex.kind == '{' ? record_literal(p) : selector(p, 0);
        if (!named && writes && at_arrow(p)) {
            arrow(p);
            item->as.port.destination = selector(p, 0);
        }
        if (with_values && writes && at_word(p, "as")) {
            advance(p);
            structural_name(p, &item->as.port.alias);
        }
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
        if (p->lex.kind == '@' && !port_attributes(p, &saved_active, &disabled, &raw_name, &spelling))
            break;
        /* `without pin NAME;` names a slot of its block the node lacks,
         * `without out NAME;` a pulse; `without target;` says it has no
         * target and works on its script's owner. `add` adds a dynamic slot
         * after the block's own. */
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
        if (!added && pulse && !saved_active && !raw_name.text.data) {
            fail_at(p, (nmf_span_t){begin, p->lex.span.end},
                    "Write 'add %s ...;' to add a pulse to this node",
                    lane == NMF_PORT_OUT ? "out" : "in");
            break;
        }
        nmf_ast_item_t *entry = allocate(p, sizeof(*entry));
        if (!entry)
            break;
        entry->as.port.added = added;
        entry->as.port.spelling = spelling;
        entry->as.port.label = raw_name;
        if (!slot(p, entry, lane, pulse, !pulse, true))
            break;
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
    nmf_ast_qualified_name_t sides[] = {item->as.order.before, item->as.order.after};
    for (size_t i = 0; i < 2 && !p->failed; ++i)
        for (size_t k = 0; k < sides[i].count; ++k)
            if (unnamed_handler(sides[i].segments[k].text)) {
                fail_at(p, sides[i].segments[k].span, "A flow has no name to order");
                break;
            }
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
            if (kind == ANNOTATION_PORT && !port_attributes(p, &saved_active, &disabled, NULL, NULL))
                break;
        }
        if (body == BODY_FSM && !at_word(p, "state")) {
            fail(p, "A state machine holds states only");
            break;
        }
        if (body != BODY_FSM && at_word(p, "state")) {
            fail(p, "A state belongs inside a state machine");
            break;
        }
        if (body != BODY_STATE && (at_word(p, "enter") || at_word(p, "exit"))) {
            fail(p, "An enter or exit block belongs inside a state");
            break;
        }
        if (word(p, "fsm")) {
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
        } else if (word(p, "flow")) {
            if (body == BODY_STATE) {
                fail(p, "A state holds no links; use a named 'on' handler inside a state");
                break;
            }
            flow_item(p, &item);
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
                fail_found(p, "Expected node, graph, link, parameter or object but found %s");
                break;
            }
            item.as.ref.object = word_name(p);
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
            need(p, ';');
        } else if (word(p, "wire")) {
            wire_item(p, &item);
        } else if (word(p, "link")) {
            connection(p, &item);
        } else if (word(p, "expose")) {
            exposure(p, &item);
        } else if (word(p, "graph")) {
            item.kind = NMF_ITEM_GRAPH;
            structural_name(p, &item.as.graph.name);
            item.as.graph.items = items(p, depth + 1, BODY_GRAPH);
        } else if (word(p, "operation")) {
            operation_item(p, &item);
            need(p, ';');
        } else if (word(p, "node")) {
            item.kind = NMF_ITEM_NODE;
            structural_name(p, &item.as.node.name);
            need(p, ':');
            item.as.node.type = type_name(p);
            item.as.node.prototype_guid = prototype_selector(p, &item.as.node.type, &item.as.node.guid);
            /* `Op<Name>` names the operation, as a call names it. */
            if (!item.as.node.prototype_guid && take(p, '<')) {
                if (structural_name(p, &item.as.node.operation) &&
                    (!item.as.node.operation.text.size || has_nul(item.as.node.operation.text)))
                    fail_at(p, item.as.node.operation.span, "An operation name cannot be empty or contain NUL");
                need(p, '>');
            }
            if (p->lex.kind == '(')
                item.as.node.arguments = type_arguments(p, &item.as.node.has_arguments);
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
                item.as.node.body = items(p, depth + 1, BODY_GRAPH);
                slots_only(p, item.as.node.body, "A node's body lists");
                for (size_t i = 0; !p->failed && i < item.as.node.body.count; i++)
                    item.as.node.body.data[i]->as.port.given = true;
            }
        } else if (slot_kind(p, &lane, &pulse)) {
            if (!slot(p, &item, lane, pulse, false, false))
                break;
            item.span = span_from(p, begin);
            if (!saved_port(p, &item, saved_active, disabled))
                break;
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
    ON_NODE = 64, ON_GRAPH = 128, ON_OVERLAY = 256, ON_PORT = 512
};
static const struct {
    const char *name;
    unsigned on;
    bool type;
} known_attributes[] = {
    {"file_id", ON_SCRIPT | ON_OBJECT, false}, {"base_sha256", ON_SCRIPT | ON_OBJECT | ON_DOCUMENT | ON_OVERLAY, false},
    {"guid", ON_BLOCK | ON_TYPE | ON_OPERATION, false}, {"version", ON_BLOCK, false},
    {"compatible_class", ON_BLOCK, true},  {"variable", ON_BLOCK, false},
    {"creates", ON_BLOCK, false},          {"messages", ON_BLOCK, false},
    {"editor", ON_BLOCK, false},           {"size", ON_TYPE, false},
    {"derives", ON_TYPE, true},            {"class", ON_TYPE, false},
    {"section", 0, false},                 {"format", 0, false},
    {"saved_by", ON_TYPE, false},          {"variable_size", ON_TYPE, false},
    {"no_endian_conversion", ON_TYPE, false}, {"components", ON_TYPE, false},
    {"active", ON_BLOCK, false},           {"name", ON_BLOCK, false},
    {"raw_name", ON_SCRIPT | ON_OBJECT | ON_PORT, false}, {"lift", ON_SCRIPT, false},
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
            a.value = !anchor && known_attributes[known].type ? type_value(p) : value(p, 0);
            if (!a.value)
                return false;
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
    if (v->kind != NMF_VALUE_RECORD || !v->as.record.count) {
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

static bool item_attributes(parser_t *p, nmf_ast_item_t *item, bool node)
{
    nmf_ast_root_t annotation = {0};
    if (!attributes(p, &annotation, false))
        return false;
    const nmf_ast_attribute_t *other = foreign(&annotation, node ? ON_NODE : ON_GRAPH);
    if (other) {
        fail_at(p, other->name.span, "Attribute '%s' is not allowed on a %s",
                other->name.text.data, node ? "node" : "graph");
        return false;
    }
    const nmf_ast_value_t *priority = attribute(&annotation, "priority"),
                          *layout = attribute(&annotation, "layout"),
                          *state = attribute(&annotation, "behavior_state");
    nmf_ast_item_attributes_t *saved = allocate(p, sizeof(*saved));
    if (!saved || (priority && !set_priority(p, priority, &item->as.node.priority)) ||
        (layout && !set_layout(p, layout, &saved->layout)) || (state && !saved_behavior_state(p, state)))
        return false;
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
        fail(p, "A block without parameters is written 'block Name { ... }'");
        return;
    }
    while (!p->failed) {
        nmf_ast_parameter_t parameter = {0};
        identifier(p, &parameter.name);
        need(p, ':');
        single_type(p, &parameter.type);
        if (take(p, '='))
            parameter.fallback = selector(p, 0);
        PUSH(p, list, parameter);
        if (!take(p, ','))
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
    if (state->kind != NMF_VALUE_RECORD || !state->as.record.count) {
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
            fail(p, "A flow does not belong in an anchored script; use link or a named 'on' handler");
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
                    connection(p, record.item);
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
        /* The event proof already covers a relay's complete object and
         * connections. It is a declaration in the reconstructed program. */
        if (events && !record.file_id) {
            record.item = allocate(p, sizeof(*record.item));
            if (!record.item)
                return false;
            record.item->kind = NMF_ITEM_NODE;
            record.item->as.node.name = record.symbol;
            record.item->as.node.type = record.type;
            record.type = (nmf_ast_type_name_t){0};
        }
        if (p->failed)
            return false;
        if (record.file_id && !record.item && word(p, "with")) {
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

/* script Name on owner ...; false abandons the declaration. */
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

/* `{key: value, ...}`: a record of values, as an object's fields are
 * written but without references. */
static nmf_ast_expr_t *record_literal(parser_t *p)
{
    return value_expr(p, object_value(p, 1, OBJECT_EDIT));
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
    if (!structural_name(p, &root->name) || !need_word(p, "on"))
        return false;
    size_t begin = p->lex.span.begin;
    uint64_t owner = 0;
    if (!anchored && p->lex.kind == NMF_TOKEN_IDENTIFIER && !nmf_reserved_word(token_text(p), token_size(p))) {
        if (!identifier(p, &root->as.script.owner_symbol))
            return false;
    } else if (!word(p, "none")) {
        if (!need_word(p, "object") || !need(p, '(') || !need_word(p, "file_id") || !need(p, ':'))
            return false;
        nmf_span_t digits = p->lex.span;
        if (!integer(p, &owner) || !need(p, ')'))
            return false;
        if (!owner) {
            fail_at(p, digits, "The owner's file ID must be positive; write 'none' for no owner");
            return false;
        }
    }
    nmf_ast_value_t *file_id = new_value(p, NMF_VALUE_UNSIGNED, begin);
    if (!file_id)
        return false;
    file_id->as.unsigned_integer = owner;
    root->as.script.owner = file_id;
    if (anchored) {
        root->kind = NMF_ROOT_EXACT_SCRIPT;
        return records(p, 0, false, lift != NULL, control_lift, root,
                       &root->as.script.records, &root->as.script.record_count);
    }
    if (take(p, '=')) {
        bool present = false;
        root->kind = NMF_ROOT_INSTANCE;
        root->as.script.type = type_name(p);
        if (p->lex.kind == '(')
            root->as.script.arguments = type_arguments(p, &present);
        need(p, ';');
    } else {
        root->kind = NMF_ROOT_SCRIPT;
        root->as.script.items = items(p, 0, BODY_GRAPH);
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
    if (p->lex.kind == '(')
        parameters(p, root);
    p->external = external;
    root->as.block.items = items(p, depth, BODY_GRAPH);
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
    root->kind = NMF_ROOT_TYPE;
    if (!structural_name(p, &root->name))
        return false;
    if (take(p, '=')) {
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
            if (p->lex.kind == '}')
                fail(p, "Expected a type member after ','");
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
    if (!structural_name(p, &root->name) || !need(p, '{'))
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
                !qualified_type(p, &parameter.type))
                break;
            PUSH(p, parameters, parameter);
            if (!take(p, ','))
                break;
        }
        nmf_ast_overload_t overload = {.parameters = parameters.items,
                                       .parameter_count = parameters.count};
        if (!need(p, ')') || !arrow(p) ||
            !qualified_type(p, &overload.result) || !need(p, '='))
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

/* A declaration inside a graph: attributes, then block, extern block,
 * extern type or extern operation. */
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
    if (word(p, "extern")) {
        if (word(p, "class"))
            return authored_object(p, out, NMF_ROOT_CLASS);
        if (word(p, "block") || word(p, "behavior"))
            return block_declaration(p, out, true, 0);
        if (word(p, "type"))
            return type_declaration(p, out);
        if (word(p, "operation"))
            return operation_declaration(p, out);
        if (annotated)
            fail_at(p, span_from(p, start), "An extern declaration cannot have attributes");
        out->kind = NMF_ROOT_EXTERN;
        out->as.item = allocate(p, sizeof(*out->as.item));
        if (out->as.item)
            external(p, out->as.item);
        return true;
    }
    if (word(p, "import")) {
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
        if (!identifier(p, &out->name) || !need_word(p, "on"))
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
    if (word(p, "script"))
        return script(p, out);
    if (word(p, "object"))
        return object_declaration(p, out);
    if (word(p, "document"))
        return document_declaration(p, out);
    if (word(p, "block") || word(p, "behavior"))
        return block_declaration(p, out, false, 0);
    if (word(p, "operation"))
        return operation_definition(p, out);
    fail_found(p, "Expected a declaration but found %s");
    return false;
}

nmf_ast_t *nmf_syntax_parse(nmf_source_t source, nmf_diagnostics_t *diagnostics)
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
    ast->source = (nmf_source_t){path, text.data, text.size};
    parser_t p = {.source = &ast->source, .arena = &arena, .diagnostics = diagnostics};
    nmf_lexer_start(&p.lex, ast->source);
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
        declaration->span = span_from(&p, begin);
        declaration->origin = p.source;
        PUSH(&p, roots, declaration);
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
    ast->roots = roots.items;
    ast->root_count = roots.count;
    ast->arena = arena;
    return ast;
}


const nmf_ast_expr_t *nmf_syntax_parse_expression(nmf_arena_t *arena, const char *text, size_t size,
                                                  nmf_diagnostics_t *diagnostics)
{
    parser_t p = {.arena = arena, .diagnostics = diagnostics};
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
