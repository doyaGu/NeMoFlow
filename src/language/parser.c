/* Recursive-descent parser from source text to the syntax tree in ast.h.
 * Parsing stops at the first error; the tree is returned only when the whole
 * source is accepted. */
#include "ast.h"
#include "lexer.h"
#include "trivia.h"
#include "literal.h"

#include "../model/ascii.h"
#include "../model/number.h"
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
static void unsupported(parser_t *p, const char *format, ...)
{
    va_list args;
    va_start(args, format);
    report(p, NMF_DIAGNOSTIC_CAPABILITY, p->lex.span, format, args);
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

static nmf_ast_value_t *record_value(parser_t *p, unsigned depth, size_t begin)
{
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
        bool duplicate = false;
        for (size_t i = 0; have && !duplicate && i < fields.count; i++)
            duplicate = fields.items[i].key.size == key.text.size &&
                        !memcmp(fields.items[i].key.data, key.text.data, key.text.size);
        if (!have)
            break;
        if (duplicate) {
            fail_at(p, key.span, "Duplicate record key");
            break;
        }
        if (!key.text.size || key.text.data[0] == '$' || has_nul(key.text)) {
            fail_at(p, key.span, "A record key cannot be empty, start with '$' or contain NUL");
            break;
        }
        if (!need(p, ':'))
            break;
        nmf_ast_value_t *item = value(p, depth + 1);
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
    if (kind == NMF_TOKEN_TIME || kind == NMF_TOKEN_REAL || kind == '-')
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

/* Arguments up to the closing parenthesis, which is left for the caller. */
static nmf_ast_arguments_t arguments(parser_t *p, unsigned depth)
{
    struct {
        nmf_ast_argument_t *items;
        size_t count, capacity;
    } list = {0};
    while (!p->failed && p->lex.kind != ')') {
        nmf_ast_argument_t argument = {.value = selector(p, depth)};
        if (take(p, ':')) {
            const nmf_ast_expr_t *key = argument.value;
            bool name = key && ((key->kind == NMF_EXPR_PATH && !key->as.path.count) ||
                                (key->kind == NMF_EXPR_VALUE &&
                                 key->as.value->kind == NMF_VALUE_STRING));
            if (key && !name)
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
static nmf_ast_expr_t *path(parser_t *p, unsigned depth, nmf_ast_name_t name)
{
    struct {
        nmf_ast_postfix_t *items;
        size_t count, capacity;
    } chain = {0};
    bool called = false;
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
            if (!member.quoted && port_lane(member.text) && take(p, '[')) {
                step.kind = NMF_POSTFIX_PORT;
                step.as.port.lane = member;
                step.as.port.index = selector(p, depth + 1);
                need(p, ']');
                PUSH(p, chain, step);
                break;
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
        e->as.path.postfix = chain.items;
        e->as.path.count = chain.count;
    }
    return e;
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
                ahead.kind == NMF_TOKEN_TIME)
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
        kind == '{' || at_word(p, "true") || at_word(p, "false") || at_word(p, "none") ||
        at_word(p, "bytes") || at_word(p, "guid"))
        return value_expr(p, value(p, 0));
    if (kind != NMF_TOKEN_IDENTIFIER && kind != NMF_TOKEN_STRING) {
        fail_found(p, "Expected an expression but found %s");
        return NULL;
    }
    nmf_ast_name_t name = {0};
    if (kind == NMF_TOKEN_STRING) {
        bool have = string(p, &name);
        /* A quoted name is a path only when a member follows it. */
        if (p->lex.kind != '.') {
            nmf_ast_value_t *v = have ? new_value(p, NMF_VALUE_STRING, begin) : NULL;
            if (v)
                v->as.text = name.text;
            return value_expr(p, v);
        }
    } else
        name = word_name(p);
    return path(p, depth, name);
}

static nmf_ast_expr_t *expression(parser_t *p, unsigned depth, int minimum)
{
    size_t begin = p->lex.span.begin;
    nmf_ast_expr_t *left = primary(p, depth + 1);
    while (!p->failed) {
        const char *op = NULL;
        int level = nmf_binary_token(p->lex.kind, &op);
        /* A connection arrow belongs to the declaration, not to subtraction. */
        if (p->lex.kind == '-' && p->lex.cursor < p->lex.source.size &&
            p->lex.source.text[p->lex.cursor] == '>')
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
        if (has_nul(out->text))
            fail_at(p, out->span, "A type name cannot contain NUL");
        return true;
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
    if (have && leaf.text.size == 9 && !memcmp(leaf.text.data, "prototype", 9) &&
        p->lex.kind == '<')
        unsupported(p, "explicit GUID prototype selection is not enabled");
    while (!p->failed && take(p, '.')) {
        if (quoted) {
            fail(p, "A quoted type name must be the final segment");
            break;
        }
        if (have)
            PUSH(p, segments, leaf);
        quoted = p->lex.kind == NMF_TOKEN_STRING;
        have = type_segment(p, &leaf);
    }
    if (have)
        PUSH(p, segments, leaf);
    return (nmf_ast_type_name_t){segments.items, segments.count};
}

/* A type where a declared type may be named: `Name`, or `Qualifier.Name` for
 * one at the top level of a library imported under that alias, or of this
 * file (`file`). */
static bool qualified_type(parser_t *p, nmf_ast_type_ref_t *out)
{
    size_t begin = p->lex.span.begin;
    if (at_word(p, "pulse")) {
        fail(p, "A pulse port is declared with 'in' or 'out' and no type");
        return false;
    }
    nmf_ast_type_name_t type = type_name(p);
    if (p->failed)
        return false;
    if (type.count != 1 && type.count != 2) {
        fail_at(p, span_from(p, begin), "A type is named 'Name' or 'Qualifier.Name'");
        return false;
    }
    if (!type.segments[type.count - 1].text.size) {
        fail_at(p, span_from(p, begin), "A type name cannot be empty");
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
            s.as.branch.condition = selector(p, 0);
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
        s.as.select.value = selector(p, 0);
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
        need(p, ';');
    } else if (word(p, "call")) {
        s.kind = NMF_STMT_CALL;
        s.as.call = selector(p, 0);
        need(p, ';');
    } else if (word(p, "after")) {
        s.kind = NMF_STMT_AFTER;
        identifier(p, &s.as.after.name);
        need(p, '(');
        s.as.after.arguments = arguments(p, 0);
        need(p, ')');
        if (p->lex.kind == '{')
            fail(p, "Declare the callback with 'timer'; an 'after' registration ends with ';'");
        need(p, ';');
    } else if (at_word(p, "goto") || at_word(p, "cancel")) {
        s.kind = at_word(p, "goto") ? NMF_STMT_GOTO : NMF_STMT_CANCEL;
        advance(p);
        identifier(p, &s.as.target);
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
        need(p, ';');
    } else {
        s.kind = NMF_STMT_ASSIGN;
        identifier(p, &s.as.assign.name);
        if (p->lex.kind == NMF_TOKEN_COMPOUND_ASSIGN) {
            s.as.assign.compound = *token_text(p);
            advance(p);
        } else
            need(p, '=');
        s.as.assign.value = selector(p, 0);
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
    if (!p->failed && p->lex.kind == '{') {
        fail(p, "An array is written 'extern array name = object(\"Name\") { ... }'");
        return;
    }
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
    }
    need(p, ')');
    need(p, '-');
    need(p, '>');
    qualified_type(p, &f.result);
    f.span = span_from(p, begin);
    return f;
}

static bool signed_link_delay(const nmf_ast_value_t *v)
{
    return v && ((v->kind == NMF_VALUE_SIGNED && v->as.signed_integer >= INT16_MIN) ||
                 (v->kind == NMF_VALUE_UNSIGNED && v->as.unsigned_integer <= INT16_MAX));
}

/* from -> to; after `link`, with a name and two delays for a saved edge. */
static void connection(parser_t *p, nmf_ast_item_t *item)
{
    item->kind = NMF_ITEM_CONNECT;
    const bool anchored = item->as.connect.file_id != 0;
    if (anchored && (!structural_name(p, &item->as.connect.name) || !need(p, '=')))
        return;
    item->as.connect.from = selector(p, 0);
    if (!anchored && p->lex.kind == '=') {
        fail(p, "Named pulse links are not enabled; use 'link source -> target;'");
        return;
    }
    need(p, '-');
    need(p, '>');
    item->as.connect.to = selector(p, 0);
    if (anchored && !p->failed) {
        const size_t begin = p->lex.span.begin;
        if (!need(p, '{'))
            return;
        nmf_ast_value_t *delays = record_value(p, 0, begin);
        if (!delays)
            return;
        const nmf_ast_value_t *current = nmf_ast_record_field(delays, "current_delay");
        const nmf_ast_value_t *initial = nmf_ast_record_field(delays, "initial_delay");
        if (delays->as.record.count != 2 || !current || !initial) {
            fail_at(p, delays->span, "A named link needs current_delay and initial_delay");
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

/* The fields of `lifecycle(start: ..., stop: ...)`, each once, in either order. */
static void lifecycle_fields(parser_t *p, nmf_ast_item_t *item)
{
    bool start = false, stop = false;
    need(p, '(');
    while (!p->failed && p->lex.kind != ')') {
        bool is_start = at_word(p, "start");
        if (!is_start && !at_word(p, "stop")) {
            fail_found(p, "A lifecycle has the fields start and stop, not %s");
            return;
        }
        if (is_start ? start : stop) {
            fail_found(p, "Duplicate lifecycle field %s");
            return;
        }
        advance(p);
        need(p, ':');
        identifier(p, is_start ? &item->as.lifecycle.start : &item->as.lifecycle.stop);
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

/* Whether the token after the current one is the word `text`. */
static bool next_word(const parser_t *p, const char *text)
{
    nmf_lexer_t ahead = p->lex;
    nmf_lexer_next(&ahead);
    return nmf_lexer_is(&ahead, text);
}

/* Find the declaration before validating its attributes. Malformed lists
 * are left to the attribute parser. */
static bool attributes_on_item(const parser_t *p, nmf_span_t *span)
{
    nmf_lexer_t ahead = p->lex;
    span->begin = ahead.span.begin;
    do {
        nmf_lexer_next(&ahead);
        if (ahead.kind != '[')
            return false;
        size_t depth = 1;
        do {
            nmf_lexer_next(&ahead);
            if (ahead.error || ahead.kind == NMF_TOKEN_END)
                return false;
            if (ahead.kind == '[')
                depth++;
            else if (ahead.kind == ']')
                depth--;
        } while (depth);
        span->end = ahead.span.end;
        nmf_lexer_next(&ahead);
    } while (ahead.kind == '@');
    if (nmf_lexer_is(&ahead, "extern")) {
        nmf_lexer_next(&ahead);
        if (nmf_lexer_is(&ahead, "type") || nmf_lexer_is(&ahead, "operation"))
            return false;
    }
    return !nmf_lexer_is(&ahead, "block");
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
static bool slot(parser_t *p, nmf_ast_item_t *item, nmf_port_kind_t lane, bool pulse, bool with_values)
{
    const char *word_text = lane == NMF_PORT_IN ? "in" : "out";
    advance(p);
    item->kind = NMF_ITEM_PORT;
    item->as.port.lane = lane;
    item->as.port.pulse = pulse;
    if (with_values && take(p, '[')) {
        item->as.port.override_index = selector(p, 0);
        need(p, ']');
    } else {
        /* A quoted label may be empty; an identifier may not. */
        bool have = p->lex.kind == NMF_TOKEN_STRING ? string(p, &item->as.port.name)
                                                     : structural_name(p, &item->as.port.name);
        if (have && has_nul(item->as.port.name.text))
            fail_at(p, item->as.port.name.span, "A port name cannot contain NUL");
    }
    if (pulse) {
        if (take(p, ':')) {
            if (at_word(p, "pulse"))
                fail(p, "A pulse port is written '%s NAME;' without a type", word_text);
            else
                fail(p, "A parameter is written 'p%s NAME: Type'; '%s' declares a pulse",
                     word_text, word_text);
            return false;
        }
    } else {
        if (with_values ? take(p, ':') : need(p, ':'))
            qualified_type(p, &item->as.port.type);
        if (with_values ? need(p, '=') : take(p, '='))
            item->as.port.value = selector(p, 0);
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
        bool pulse;
        if (!slot_kind(p, &lane, &pulse) || pulse) {
            fail(p, "with overrides only data slots: pin, pout, local, setting and target");
            break;
        }
        size_t begin = p->lex.span.begin;
        nmf_ast_item_t *entry = allocate(p, sizeof(*entry));
        if (!entry || !slot(p, entry, lane, false, true))
            break;
        entry->span = span_from(p, begin);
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
        if (!identifier(p, &parts[count++]))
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

static nmf_ast_items_t items(parser_t *p, unsigned depth)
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
        bool pulse;
        if (word(p, "fsm")) {
            item.kind = NMF_ITEM_FSM;
            identifier(p, &item.as.fsm.name);
            need(p, '(');
            need_word(p, "initial");
            need(p, ':');
            identifier(p, &item.as.fsm.initial);
            need(p, ')');
            item.as.fsm.items = items(p, depth + 1);
        } else if (word(p, "state")) {
            item.kind = NMF_ITEM_STATE;
            identifier(p, &item.as.graph.name);
            item.as.graph.items = items(p, depth + 1);
        } else if (at_word(p, "enter") || at_word(p, "exit")) {
            item.kind = at_word(p, "enter") ? NMF_ITEM_ENTER : NMF_ITEM_EXIT;
            advance(p);
            item.as.body = block(p, 0);
        } else if (p->lex.kind == '@' || at_word(p, "block") ||
                   (at_word(p, "extern") && (next_word(p, "block") || next_word(p, "type") ||
                                              next_word(p, "operation")))) {
            /* A block, a type or an operation declared in place. */
            nmf_span_t annotation;
            if (p->lex.kind == '@' && attributes_on_item(p, &annotation)) {
                fail_at(p, annotation, "Attributes on items are not supported; only block, "
                                       "type or operation declarations can have them here");
                break;
            }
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
            item.kind = NMF_ITEM_REG;
            identifier(p, &item.as.variable.name);
            need(p, ':');
            single_type(p, &item.as.variable.type);
            if (take(p, '='))
                item.as.variable.value = selector(p, 0);
            need(p, ';');
        } else if (word(p, "lifecycle")) {
            item.kind = NMF_ITEM_LIFECYCLE;
            if (p->lex.kind == '{') {
                fail(p, "A lifecycle is written 'lifecycle(start: Start, stop: Stop);'");
                break;
            }
            lifecycle_fields(p, &item);
        } else if (word(p, "timer")) {
            item.kind = NMF_ITEM_TIMER;
            identifier(p, &item.as.timer.name);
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
                item.as.timer.parameters = list.items;
                item.as.timer.parameter_count = list.count;
            }
            need(p, ':');
            identifier(p, &item.as.timer.clock);
            item.as.timer.body = block(p, 0);
        } else if (word(p, "order")) {
            item.kind = NMF_ITEM_ORDER;
            item.as.order.before = dispatch_name(p);
            need(p, '<');
            item.as.order.after = dispatch_name(p);
            need(p, ';');
        } else if (word(p, "on")) {
            item.kind = NMF_ITEM_HANDLER;
            identifier(p, &item.as.handler.name);
            need(p, '(');
            item.as.handler.event = selector(p, 0);
            need(p, ')');
            item.as.handler.body = block(p, 0);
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
            item.as.generate.items = items(p, depth + 1);
        } else if (word(p, "ref")) {
            item.kind = NMF_ITEM_REF;
            if (ref_object(p)) {
                fail(p, "A reference is written 'ref name: kind = selector;'");
                break;
            }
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
        } else if (word(p, "link")) {
            connection(p, &item);
        } else if (word(p, "graph")) {
            item.kind = NMF_ITEM_GRAPH;
            structural_name(p, &item.as.graph.name);
            item.as.graph.items = items(p, depth + 1);
        } else if (word(p, "operation")) {
            operation_item(p, &item);
            need(p, ';');
        } else if (word(p, "node")) {
            item.kind = NMF_ITEM_NODE;
            structural_name(p, &item.as.node.name);
            need(p, ':');
            item.as.node.type = type_name(p);
            if (p->lex.kind == '(')
                item.as.node.arguments = type_arguments(p, &item.as.node.has_arguments);
            if (word(p, "with")) {
                item.as.node.with_values = true;
                item.as.node.body = node_overrides(p);
            } else if (!take(p, ';')) {
                if (at_word(p, "exact")) {
                    fail(p, "A node body is written 'node name: Prototype { ... }'; 'exact' is "
                            "no longer written");
                    break;
                }
                if (p->lex.kind != '{') {
                    fail_found(p, "Expected ';' or a body but found %s");
                    break;
                }
                /* A body is the node's exact slots. */
                item.as.node.exact = true;
                item.as.node.body = items(p, depth + 1);
                slots_only(p, item.as.node.body, "A node's body lists");
                for (size_t i = 0; !p->failed && i < item.as.node.body.count; i++)
                    item.as.node.body.data[i]->as.port.given = true;
            }
        } else if (slot_kind(p, &lane, &pulse)) {
            if (!slot(p, &item, lane, pulse, false))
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
enum { ON_SCRIPT = 1, ON_BLOCK = 2, ON_TYPE = 4, ON_OPERATION = 8, ON_OBJECT = 16, ON_DOCUMENT = 32 };
static const struct {
    const char *name;
    unsigned on;
    bool type;
} known_attributes[] = {
    {"file_id", ON_SCRIPT | ON_OBJECT, false}, {"base_sha256", ON_SCRIPT | ON_OBJECT | ON_DOCUMENT, false},
    {"guid", ON_BLOCK | ON_TYPE | ON_OPERATION, false}, {"version", ON_BLOCK, false},
    {"compatible_class", ON_BLOCK, true},  {"variable", ON_BLOCK, false},
    {"creates", ON_BLOCK, false},          {"messages", ON_BLOCK, false},
    {"editor", ON_BLOCK, false},           {"size", ON_TYPE, false},
    {"derives", ON_TYPE, true},            {"class", ON_TYPE, false},
    {"saved_by", ON_TYPE, false},          {"variable_size", ON_TYPE, false},
    {"no_endian_conversion", ON_TYPE, false}, {"components", ON_TYPE, false},
    {"active", ON_BLOCK, false},           {"name", ON_BLOCK, false},
    {"raw_name", ON_SCRIPT | ON_OBJECT, false},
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
static bool attributes(parser_t *p, nmf_ast_root_t *root)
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
            if (!p->failed && p->lex.kind == '=') {
                fail(p, "Attributes are written '@[key: value]'");
                return false;
            }
            if (!need(p, ':'))
                return false;
            a.value = known_attributes[known].type ? type_value(p) : value(p, 0);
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

static bool record_anchor(parser_t *p, nmf_ast_record_t *record)
{
    advance(p); /* @ */
    if (!need(p, '[') || !need_word(p, "file_id") || !need(p, ':'))
        return false;
    uint64_t file_id = 0;
    const nmf_span_t span = p->lex.span;
    if (!integer(p, &file_id))
        return false;
    while (take(p, ',')) {
        if (!record->raw_name && word(p, "raw_name")) {
            if (!need(p, ':'))
                return false;
            record->raw_name = value(p, 0);
            if (!saved_name(p, record->raw_name))
                return false;
        } else if (!record->saved_active && word(p, "saved_active")) {
            if (!need(p, ':') || !need_word(p, "true"))
                return false;
            record->saved_active = true;
        } else if (!record->operation && word(p, "operation")) {
            if (!need(p, ':'))
                return false;
            record->operation = value(p, 0);
            if (!saved_operation(p, record->operation))
                return false;
        } else if (!record->cell_type && word(p, "cell_type")) {
            if (!need(p, ':') || !(record->cell_type = value(p, 0)))
                return false;
            if (record->cell_type->kind != NMF_VALUE_GUID) {
                fail_at(p, record->cell_type->span, "cell_type must be a type GUID");
                return false;
            }
        } else {
            fail_found(p, "Expected an unused raw_name, saved_active, operation or cell_type attribute but found %s");
            return false;
        }
    }
    if (!need(p, ']'))
        return false;
    if (!file_id || file_id > UINT32_MAX) {
        fail_at(p, span, "An item anchor needs a positive 32-bit file_id");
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
    if (record->raw_name) {
        if (!port && !at_word(p, "node") && !at_word(p, "graph")) {
            fail_found(p, "Expected an interface slot, local, node or graph after the raw_name assertion but found %s");
            return false;
        }
    } else if (!(port && (pulse || lane == NMF_PORT_LOCAL || lane == NMF_PORT_SETTING)) &&
               !at_word(p, "graph") && !at_word(p, "node") && !at_word(p, "link")) {
        fail_found(p, "Expected a pulse port, graph, node or named link after the file_id anchor but found %s");
        return false;
    }
    record->file_id = (uint32_t)file_id;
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
    else if (!(behavior ? structural_name(p, &record->symbol) : identifier(p, &record->symbol)))
        return false;
    return need(p, '=');
}

/* The items of an anchored script: raw records, `raw kind symbol = { ... };`,
 * nodes that stand for instances of blocks with identity,
 * `node name: Alias.Block;`, operations that stand for parameter operations,
 * `operation o_7: Alias.Op(Type, Type) -> Type;`, and what their inputs
 * read, `link o_5 -> o_7.pin[0];`. Simple pulse graphs can also assert
 * their interface, children and control links with ordinary items or named links. */
static bool records(parser_t *p, unsigned depth, bool document, nmf_ast_record_t **out, size_t *count)
{
    struct {
        nmf_ast_record_t *items;
        size_t count, capacity;
    } list = {0};
    if (depth > BLOCK_DEPTH) {
        fail(p, "Graph bodies are nested too deeply");
        return false;
    }
    if (!need(p, '{'))
        return false;
    while (!p->failed && p->lex.kind != '}') {
        nmf_ast_record_t record = {0};
        const size_t begin = p->lex.span.begin;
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
        if (port || graph || at_word(p, "operation") || at_word(p, "link")) {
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
                if (!slot(p, record.item, lane, pulse, false))
                    return false;
                record.symbol = record.item->as.port.name;
            } else {
                record.object = word_name(p);
                if (graph) {
                    record.item->kind = NMF_ITEM_GRAPH;
                    if (!structural_name(p, &record.symbol) ||
                        !records(p, depth + 1, false, &record.item->as.graph.records,
                                 &record.item->as.graph.record_count))
                        return false;
                    record.item->as.graph.name = record.symbol;
                } else if (operation) {
                    operation_item(p, record.item);
                    need(p, ';');
                    record.symbol = record.item->as.operation.name;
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
        if (p->failed || !need(p, ';'))
            return false;
        for (size_t i = 0; i < list.count; i++)
            if (nmf_text_equal(list.items[i].symbol.text, record.symbol.text))
                fail_at(p, record.symbol.span, "Duplicate item '%s'", record.symbol.text.data);
        PUSH(p, list, record);
    }
    *out = list.items;
    *count = list.count;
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

static bool object_declaration(parser_t *p, nmf_ast_root_t *root)
{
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
    return records(p, 0, true, &root->as.document.records, &root->as.document.record_count);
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
                           *raw_name = attribute(root, "raw_name");
    bool anchored = anchor || hash || raw_name;
    if (anchored && !root_anchor(p, root, "script"))
        return false;
    if (p->failed)
        return false;
    if (!structural_name(p, &root->name) || !need_word(p, "on"))
        return false;
    size_t begin = p->lex.span.begin;
    uint64_t owner = 0;
    if (!word(p, "none")) {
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
        return records(p, 0, false, &root->as.script.records, &root->as.script.record_count);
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
        root->as.script.items = items(p, 0);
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
    root->as.block.items = items(p, depth);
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
                m.value = value(p, 0);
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
        if (!need(p, ')') || !need(p, '-') || !need(p, '>') ||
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
    if (!attributes(p, out))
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
    if (annotated && !attributes(p, out))
        return false;
    if (word(p, "extern")) {
        if (word(p, "block"))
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
        constant(p, out);
        return true;
    }
    if (word(p, "overlay")) {
        if (!identifier(p, &out->name) || !need_word(p, "on"))
            return false;
        nmf_ast_expr_t *subject = selector(p, 0);
        if (subject && subject->kind == NMF_EXPR_PATH &&
            !subject->as.path.name.quoted && nmf_text_is(subject->as.path.name.text, "object")) {
            out->kind = NMF_ROOT_OBJECT_OVERLAY;
            out->as.object_overlay.selector = subject;
            if (!need(p, '{') || !need_word(p, "set"))
                return false;
            out->as.object_overlay.target = selector(p, 0);
            if (!need(p, '='))
                return false;
            out->as.object_overlay.value = selector(p, 0);
            return need(p, ';') && need(p, '}');
        }
        out->kind = NMF_ROOT_OVERLAY;
        out->as.overlay.selector = subject;
        out->as.overlay.items = items(p, 0);
        return true;
    }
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
    if (at_word(p, "complete") && next_word(p, "script")) {
        fail(p, "A script is written 'script Name on ...'; 'complete' is no longer written");
        return false;
    }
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
    if (!p.failed && !roots.count)
        fail(&p, "The source has no declarations");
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
