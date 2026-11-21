/* Recursive-descent parser from source text to the syntax tree in ast.h.
 * Parsing stops at the first error; the tree is returned only when the whole
 * source is accepted. */
#include "ast.h"
#include "lexer.h"
#include "literal.h"

#include <ctype.h>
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
    BLOCK_DEPTH = 32       /* Nested statements, and nested graph bodies. */
};

typedef struct parser {
    flow_lexer_t lex;
    flow_arena_t *arena;
    flow_diagnostics_t *diagnostics;
    size_t previous_end; /* End of the last consumed token. */
    bool scoped;         /* The text was printed from an elaborated tree. */
    bool failed;
} parser_t;

/* ---- Errors and tokens ------------------------------------------------- */

/* Only the first error is recorded: later ones are usually its consequences. */
static void report(parser_t *p, flow_diagnostic_code_t code, flow_span_t span, const char *format,
                   va_list args)
{
    if (p->failed)
        return;
    p->failed = true;
    char message[192];
    vsnprintf(message, sizeof(message), format, args);
    flow_diagnostics_add(p->diagnostics, code, NULL, span, "%s", message);
}
static void fail_at(parser_t *p, flow_span_t span, const char *format, ...)
{
    va_list args;
    va_start(args, format);
    report(p, FLOW_DIAGNOSTIC_SYNTAX, span, format, args);
    va_end(args);
}
static void fail(parser_t *p, const char *format, ...)
{
    va_list args;
    va_start(args, format);
    report(p, FLOW_DIAGNOSTIC_SYNTAX, p->lex.span, format, args);
    va_end(args);
}
static void unsupported(parser_t *p, const char *format, ...)
{
    va_list args;
    va_start(args, format);
    report(p, FLOW_DIAGNOSTIC_CAPABILITY, p->lex.span, format, args);
    va_end(args);
}
static void out_of_memory(parser_t *p)
{
    if (!p->failed)
        flow_diagnostics_add(p->diagnostics, FLOW_DIAGNOSTIC_MEMORY, NULL, p->lex.span, "Out of memory");
    p->failed = true;
}
static void *allocate(parser_t *p, size_t size)
{
    void *memory = flow_arena_alloc(p->arena, size);
    if (!memory)
        out_of_memory(p);
    return memory;
}

typedef struct shown {
    char text[40];
} shown_t;
/* The current token as it appears in a message. */
static shown_t found(const parser_t *p)
{
    shown_t out;
    if (p->lex.kind == FLOW_TOKEN_END) {
        snprintf(out.text, sizeof(out.text), "the end of the source");
        return out;
    }
    const char *s = p->lex.source.text + p->lex.span.begin;
    size_t size = p->lex.span.end - p->lex.span.begin, n = 0;
    out.text[n++] = '\'';
    for (size_t i = 0; i < size && n < 28; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c < 32 || c > 126)
            break;
        out.text[n++] = (char)c;
    }
    if (n == 1 && size) {
        snprintf(out.text, sizeof(out.text), "byte 0x%02X", (unsigned char)s[0]);
        return out;
    }
    if (n - 1 < size)
        n += (size_t)snprintf(out.text + n, sizeof(out.text) - n, "...");
    snprintf(out.text + n, sizeof(out.text) - n, "'");
    return out;
}
static const char *spelling(int kind)
{
    static char single[2];
    switch (kind) {
    case FLOW_TOKEN_RANGE:
        return "..";
    case FLOW_TOKEN_RANGE_INCLUSIVE:
        return "..=";
    default:
        single[0] = (char)kind;
        return single;
    }
}
static void advance(parser_t *p)
{
    p->previous_end = p->lex.span.end;
    flow_lexer_next(&p->lex);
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
    fail(p, "Expected '%s' but found %s", spelling(kind), found(p).text);
    return false;
}
static bool at_word(const parser_t *p, const char *word)
{
    return flow_lexer_is(&p->lex, word);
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
    fail(p, "Expected '%s' but found %s", text, found(p).text);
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
static flow_span_t span_from(const parser_t *p, size_t begin)
{
    return (flow_span_t){begin, p->previous_end > begin ? p->previous_end : begin};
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

bool flow_reserved_word(const char *text, size_t size)
{
    static const char *const reserved[] = {
        "module",    "complete", "script",   "overlay", "on",     "extern",    "object",
        "parameter", "column",   "in",       "out",     "const",  "reg",       "local",
        "setting",   "this",     "pulse",    "wire",    "graph",  "node",      "operation",
        "raw",       "io",       "behavior", "connect", "link",   "expose",    "as",
        "ref",       "delete",   "region",   "replace", "with",   "lifecycle", "generate",
        "for",       "step",     "let",      "update",  "if",     "else",      "case",
        "default",   "call",     "emit",     "after",   "cancel", "goto",      "return",
        "fsm",       "state",    "enter",    "exit",    "true",   "false",     "none",
        "self",      "_"};
    for (size_t i = 0; i < sizeof(reserved) / sizeof(*reserved); i++)
        if (strlen(reserved[i]) == size && !memcmp(text, reserved[i], size))
            return true;
    return false;
}

/* The current identifier token as a name, whatever word it is. */
static flow_ast_name_t word_name(parser_t *p)
{
    flow_ast_name_t name = {.span = p->lex.span};
    name.text = flow_arena_text(p->arena, token_text(p), token_size(p));
    if (!name.text.data)
        out_of_memory(p);
    advance(p);
    return name;
}
static bool identifier(parser_t *p, flow_ast_name_t *out)
{
    if (p->failed)
        return false;
    if (p->lex.kind != FLOW_TOKEN_IDENTIFIER) {
        fail(p, "Expected a name but found %s", found(p).text);
        return false;
    }
    if (flow_reserved_word(token_text(p), token_size(p))) {
        fail(p, "%s is a reserved word and cannot name a declaration", found(p).text);
        return false;
    }
    *out = word_name(p);
    return out->text.data != NULL;
}
static bool string(parser_t *p, flow_ast_name_t *out)
{
    if (p->failed)
        return false;
    if (p->lex.kind != FLOW_TOKEN_STRING) {
        fail(p, "Expected a quoted string but found %s", found(p).text);
        return false;
    }
    flow_ast_name_t name = {.quoted = true, .span = p->lex.span};
    bool ok = flow_literal_decode_string(p->arena, token_text(p), token_size(p), &name.text);
    if (!ok)
        fail(p, "Invalid string escape or encoding");
    advance(p);
    if (ok)
        *out = name;
    return ok;
}
static bool has_nul(flow_text_t text)
{
    return text.size && memchr(text.data, 0, text.size);
}
/* A declared name: an identifier, or a non-empty quoted name. */
static bool structural_name(parser_t *p, flow_ast_name_t *out)
{
    bool ok = p->lex.kind == FLOW_TOKEN_STRING ? string(p, out) : identifier(p, out);
    if (!ok)
        return false;
    if (!out->text.size || has_nul(out->text)) {
        fail_at(p, out->span, "A name cannot be empty or contain NUL");
        return false;
    }
    return true;
}
/* Dots and brackets in a name are how elaboration writes the scope of a
 * generated declaration, so source text may not use them. Text printed from
 * an elaborated tree has them. */
static void unscoped(parser_t *p, flow_ast_name_t name)
{
    if (!p->scoped && name.text.data && strpbrk(name.text.data, ".[]"))
        fail_at(p, name.span, "A declared name cannot contain '.', '[' or ']'");
}
static bool binding_name(parser_t *p, flow_ast_name_t *out)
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
    if (p->lex.kind != FLOW_TOKEN_INTEGER) {
        fail(p, "Expected an integer but found %s", found(p).text);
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
        n = n * base + (isdigit((unsigned char)s[i]) ? (unsigned)(s[i] - '0')
                                                     : (unsigned)(tolower((unsigned char)s[i]) - 'a') + 10);
    if (n > UINT32_MAX) {
        fail(p, "Integer does not fit a 32-bit field");
        return false;
    }
    *out = n;
    advance(p);
    return true;
}

static flow_ast_value_t *new_value(parser_t *p, flow_value_kind_t kind, size_t begin)
{
    flow_ast_value_t *v = allocate(p, sizeof(*v));
    if (v) {
        v->kind = kind;
        v->span = span_from(p, begin);
    }
    return v;
}
static flow_ast_value_t *integer_value(parser_t *p, bool negative, size_t begin)
{
    flow_span_t digits = p->lex.span;
    uint64_t n;
    if (!integer(p, &n))
        return NULL;
    if (negative && n > 2147483648ULL) {
        fail_at(p, digits, "Integer does not fit a 32-bit field");
        return NULL;
    }
    /* Zero has no sign. */
    flow_ast_value_t *v = new_value(p, negative && n ? FLOW_VALUE_SIGNED : FLOW_VALUE_UNSIGNED, begin);
    if (v && v->kind == FLOW_VALUE_SIGNED)
        v->as.signed_integer = -(int64_t)n;
    else if (v)
        v->as.unsigned_integer = n;
    return v;
}
/* The current number token as NUL-terminated text for strtod. */
static const char *number_text(parser_t *p)
{
    flow_text_t text = flow_arena_text(p->arena, token_text(p), token_size(p));
    if (!text.data)
        out_of_memory(p);
    return text.data;
}

/* ---- Literal values ---------------------------------------------------- */

static flow_ast_value_t *value(parser_t *p, unsigned depth);

static flow_ast_value_t *signed_number(parser_t *p)
{
    size_t begin = p->lex.span.begin;
    bool negative = take(p, '-');
    if (p->lex.kind == FLOW_TOKEN_TIME) {
        const char *text = number_text(p);
        if (!text)
            return NULL;
        char *end = NULL;
        errno = 0;
        double amount = strtod(text, &end);
        bool valid = !errno && end != text && (!strcmp(end, "ms") || !strcmp(end, "s"));
        double ms = valid && *end == 's' ? amount * 1000.0 : amount;
        if (!valid || !isfinite(ms) || ms > FLT_MAX || (ms != 0.0 && (float)ms == 0.0f)) {
            fail(p, "Time literal must fit finite binary32 milliseconds");
            return NULL;
        }
        advance(p);
        flow_ast_value_t *v = new_value(p, FLOW_VALUE_TIME, begin);
        if (v)
            v->as.real = negative ? -ms : ms;
        return v;
    }
    if (p->lex.kind != FLOW_TOKEN_REAL)
        return integer_value(p, negative, begin);
    const char *text = number_text(p);
    if (!text)
        return NULL;
    char *end = NULL;
    errno = 0;
    double x = strtod(text, &end);
    if (errno || !end || *end || !isfinite(x)) {
        fail(p, "Invalid finite real literal");
        return NULL;
    }
    advance(p);
    flow_ast_value_t *v = new_value(p, FLOW_VALUE_REAL, begin);
    if (v)
        v->as.real = negative ? -x : x;
    return v;
}

/* bytes"00ff" or guid"01234567-89abcdef"; the prefix was just consumed. */
static flow_ast_value_t *tagged_literal(parser_t *p, bool guid, size_t begin, size_t prefix_end)
{
    if (p->failed)
        return NULL;
    if (p->lex.span.begin != prefix_end || p->lex.kind != FLOW_TOKEN_STRING ||
        memchr(token_text(p), '\\', token_size(p))) {
        fail(p, "%s must be followed directly by a quoted string without escapes",
             guid ? "guid" : "bytes");
        return NULL;
    }
    flow_ast_name_t digits;
    if (!string(p, &digits))
        return NULL;
    size_t n = digits.text.size;
    const char *text = digits.text.data;
    bool valid = guid ? n == 17 && text[8] == '-' : n % 2 == 0;
    for (size_t i = 0; valid && i < n; i++)
        valid = (guid && i == 8) || isxdigit((unsigned char)text[i]);
    if (!valid) {
        fail_at(p, digits.span, guid ? "A GUID literal is two groups of eight hexadecimal digits"
                                     : "A bytes literal is pairs of hexadecimal digits");
        return NULL;
    }
    char *lower = allocate(p, n + 1);
    flow_ast_value_t *v = lower ? new_value(p, guid ? FLOW_VALUE_GUID : FLOW_VALUE_BYTES, begin) : NULL;
    if (!v)
        return NULL;
    for (size_t i = 0; i < n; i++)
        lower[i] = (char)tolower((unsigned char)text[i]);
    v->as.text = (flow_text_t){lower, n};
    return v;
}

static flow_ast_value_t *array_value(parser_t *p, unsigned depth, size_t begin)
{
    struct {
        flow_ast_value_t **items;
        size_t count, capacity;
    } items = {0};
    while (!p->failed && p->lex.kind != ']') {
        flow_ast_value_t *item = value(p, depth + 1);
        if (!item)
            return NULL;
        PUSH(p, items, item);
        if (!take(p, ','))
            break;
    }
    if (!need(p, ']'))
        return NULL;
    flow_ast_value_t *v = new_value(p, FLOW_VALUE_ARRAY, begin);
    if (v) {
        v->as.array.items = items.items;
        v->as.array.count = items.count;
    }
    return v;
}

static flow_ast_value_t *record_value(parser_t *p, unsigned depth, size_t begin)
{
    struct {
        flow_ast_field_t *items;
        size_t count, capacity;
    } fields = {0};
    while (!p->failed && p->lex.kind != '}') {
        flow_ast_name_t key = {0};
        bool have = false;
        if (p->lex.kind == FLOW_TOKEN_IDENTIFIER) {
            key = word_name(p);
            have = key.text.data != NULL;
        } else if (p->lex.kind == FLOW_TOKEN_STRING)
            have = string(p, &key);
        else {
            fail(p, "Expected a record key but found %s", found(p).text);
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
        flow_ast_value_t *item = value(p, depth + 1);
        if (!item)
            break;
        flow_ast_field_t field = {key.text, item};
        PUSH(p, fields, field);
        if (!take(p, ','))
            break;
    }
    if (!need(p, '}'))
        return NULL;
    flow_ast_value_t *v = new_value(p, FLOW_VALUE_RECORD, begin);
    if (v) {
        v->as.record.fields = fields.items;
        v->as.record.count = fields.count;
    }
    return v;
}

static flow_ast_value_t *value(parser_t *p, unsigned depth)
{
    if (p->failed)
        return NULL;
    if (depth > VALUE_DEPTH) {
        fail(p, "Values are nested too deeply");
        return NULL;
    }
    size_t begin = p->lex.span.begin;
    int kind = p->lex.kind;
    if (kind == FLOW_TOKEN_TIME || kind == FLOW_TOKEN_REAL || kind == '-')
        return signed_number(p);
    if (kind == FLOW_TOKEN_INTEGER)
        return integer_value(p, false, begin);
    if (kind == FLOW_TOKEN_STRING) {
        flow_ast_name_t text;
        if (!string(p, &text))
            return NULL;
        flow_ast_value_t *v = new_value(p, FLOW_VALUE_STRING, begin);
        if (v)
            v->as.text = text.text;
        return v;
    }
    if (at_word(p, "true") || at_word(p, "false")) {
        bool truth = at_word(p, "true");
        advance(p);
        flow_ast_value_t *v = new_value(p, FLOW_VALUE_BOOL, begin);
        if (v)
            v->as.boolean = truth;
        return v;
    }
    if (word(p, "none"))
        return new_value(p, FLOW_VALUE_NONE, begin);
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
    fail(p, "Expected a literal value but found %s", found(p).text);
    return NULL;
}

/* ---- Expressions ------------------------------------------------------- */

static flow_ast_expr_t *expression(parser_t *p, unsigned depth, int minimum);

static flow_ast_expr_t *selector(parser_t *p, unsigned depth)
{
    return expression(p, depth, 0);
}
static flow_ast_expr_t *new_expr(parser_t *p, flow_expr_kind_t kind, size_t begin)
{
    flow_ast_expr_t *e = allocate(p, sizeof(*e));
    if (e) {
        e->kind = kind;
        e->span = span_from(p, begin);
    }
    return e;
}
static flow_ast_expr_t *value_expr(parser_t *p, flow_ast_value_t *v)
{
    flow_ast_expr_t *e = v ? new_expr(p, FLOW_EXPR_VALUE, v->span.begin) : NULL;
    if (e)
        e->as.value = v;
    return e;
}

/* Arguments up to the closing parenthesis, which is left for the caller. */
static flow_ast_arguments_t arguments(parser_t *p, unsigned depth)
{
    struct {
        flow_ast_argument_t *items;
        size_t count, capacity;
    } list = {0};
    while (!p->failed && p->lex.kind != ')') {
        flow_ast_argument_t argument = {.value = selector(p, depth)};
        if (take(p, ':')) {
            argument.key = argument.value;
            argument.value = selector(p, depth);
        }
        PUSH(p, list, argument);
        if (!take(p, ','))
            break;
    }
    return (flow_ast_arguments_t){list.items, list.count};
}

static bool port_lane(flow_text_t name)
{
    static const char *const lanes[] = {"in", "out", "pin", "pout", "local", "setting", "target"};
    for (size_t i = 0; i < sizeof(lanes) / sizeof(*lanes); i++)
        if (strlen(lanes[i]) == name.size && !memcmp(name.data, lanes[i], name.size))
            return true;
    return false;
}

/* A name followed by calls, indices and members. */
static flow_ast_expr_t *path(parser_t *p, unsigned depth, flow_ast_name_t name)
{
    struct {
        flow_ast_postfix_t *items;
        size_t count, capacity;
    } chain = {0};
    bool called = false;
    for (;;) {
        flow_ast_postfix_t step = {0};
        if (take(p, '(')) {
            if (called) {
                fail(p, "A path can contain only one call");
                break;
            }
            called = true;
            step.kind = FLOW_POSTFIX_CALL;
            step.as.call = arguments(p, depth + 1);
            need(p, ')');
        } else if (take(p, '[')) {
            step.kind = FLOW_POSTFIX_INDEX;
            step.as.index = selector(p, depth + 1);
            need(p, ']');
        } else if (take(p, '.')) {
            if (p->lex.kind != FLOW_TOKEN_IDENTIFIER && p->lex.kind != FLOW_TOKEN_STRING) {
                fail(p, "Expected a member name but found %s", found(p).text);
                break;
            }
            flow_ast_name_t member = {0};
            bool have = true;
            if (p->lex.kind == FLOW_TOKEN_STRING)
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
                step.kind = FLOW_POSTFIX_PORT;
                step.as.port.lane = member;
                step.as.port.index = selector(p, depth + 1);
                need(p, ']');
                PUSH(p, chain, step);
                break;
            }
            step.kind = FLOW_POSTFIX_MEMBER;
            step.as.member = member;
        } else
            break;
        PUSH(p, chain, step);
    }
    flow_ast_expr_t *e = new_expr(p, FLOW_EXPR_PATH, name.span.begin);
    if (e) {
        e->as.path.name = name;
        e->as.path.postfix = chain.items;
        e->as.path.count = chain.count;
    }
    return e;
}

static flow_ast_expr_t *primary(parser_t *p, unsigned depth)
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
            /* A minus sign directly before a number belongs to the literal. */
            size_t q = p->lex.cursor;
            while (q < p->lex.source.size && isspace((unsigned char)p->lex.source.text[q]))
                q++;
            if (q < p->lex.source.size && isdigit((unsigned char)p->lex.source.text[q]))
                return value_expr(p, value(p, 0));
        }
        advance(p);
        flow_ast_expr_t *operand = expression(p, depth + 1, 7);
        flow_ast_expr_t *e = new_expr(p, FLOW_EXPR_UNARY, begin);
        if (e) {
            e->as.unary.op = (char)kind;
            e->as.unary.operand = operand;
        }
        return e;
    }
    if (take(p, '(')) {
        flow_ast_expr_t *inner = selector(p, depth + 1);
        need(p, ')');
        return inner;
    }
    if (take(p, '[')) {
        struct {
            flow_ast_expr_t **items;
            size_t count, capacity;
        } list = {0};
        while (!p->failed && p->lex.kind != ']') {
            flow_ast_expr_t *item = selector(p, depth + 1);
            if (item)
                PUSH(p, list, item);
            if (!take(p, ','))
                break;
        }
        need(p, ']');
        flow_ast_expr_t *e = new_expr(p, FLOW_EXPR_LIST, begin);
        if (e) {
            e->as.list.items = list.items;
            e->as.list.count = list.count;
        }
        return e;
    }
    if (kind == FLOW_TOKEN_INTEGER || kind == FLOW_TOKEN_REAL || kind == FLOW_TOKEN_TIME ||
        kind == '{' || at_word(p, "true") || at_word(p, "false") || at_word(p, "none") ||
        at_word(p, "bytes") || at_word(p, "guid"))
        return value_expr(p, value(p, 0));
    if (kind != FLOW_TOKEN_IDENTIFIER && kind != FLOW_TOKEN_STRING) {
        fail(p, "Expected an expression but found %s", found(p).text);
        return NULL;
    }
    flow_ast_name_t name = {0};
    if (kind == FLOW_TOKEN_STRING) {
        bool have = string(p, &name);
        /* A quoted name is a path only when a member follows it. */
        if (p->lex.kind != '.') {
            flow_ast_value_t *v = have ? new_value(p, FLOW_VALUE_STRING, begin) : NULL;
            if (v)
                v->as.text = name.text;
            return value_expr(p, v);
        }
    } else
        name = word_name(p);
    return path(p, depth, name);
}

static int precedence(int kind, const char **op)
{
    static const struct {
        int kind, level;
        const char *op;
    } table[] = {
        {FLOW_TOKEN_OR, 1, "||"},         {FLOW_TOKEN_AND, 2, "&&"},
        {FLOW_TOKEN_EQUAL, 3, "=="},      {FLOW_TOKEN_NOT_EQUAL, 3, "!="},
        {'<', 4, "<"},                    {'>', 4, ">"},
        {FLOW_TOKEN_LESS_EQUAL, 4, "<="}, {FLOW_TOKEN_GREATER_EQUAL, 4, ">="},
        {'+', 5, "+"},                    {'-', 5, "-"},
        {'*', 6, "*"},                    {'/', 6, "/"},
        {'%', 6, "%"},
    };
    for (size_t i = 0; i < sizeof(table) / sizeof(*table); i++)
        if (table[i].kind == kind) {
            *op = table[i].op;
            return table[i].level;
        }
    return -1;
}

static flow_ast_expr_t *expression(parser_t *p, unsigned depth, int minimum)
{
    size_t begin = p->lex.span.begin;
    flow_ast_expr_t *left = primary(p, depth + 1);
    while (!p->failed) {
        const char *op = NULL;
        int level = precedence(p->lex.kind, &op);
        /* A connection arrow belongs to the declaration, not to subtraction. */
        if (p->lex.kind == '-' && p->lex.cursor < p->lex.source.size &&
            p->lex.source.text[p->lex.cursor] == '>')
            break;
        if (level < minimum)
            break;
        advance(p);
        flow_ast_expr_t *right = expression(p, depth + 1, level + 1);
        flow_ast_expr_t *e = new_expr(p, FLOW_EXPR_BINARY, begin);
        if (e) {
            e->as.binary.op = op;
            e->as.binary.left = left;
            e->as.binary.right = right;
        }
        left = e;
    }
    if (!minimum && take(p, '?')) {
        flow_ast_expr_t *then = selector(p, depth + 1);
        need(p, ':');
        flow_ast_expr_t *otherwise = selector(p, depth + 1);
        flow_ast_expr_t *e = new_expr(p, FLOW_EXPR_CONDITIONAL, begin);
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

static bool type_segment(parser_t *p, flow_ast_name_t *out)
{
    if (p->lex.kind == FLOW_TOKEN_STRING) {
        if (!string(p, out))
            return false;
        if (has_nul(out->text))
            fail_at(p, out->span, "A type name cannot contain NUL");
        return true;
    }
    if (p->lex.kind != FLOW_TOKEN_IDENTIFIER) {
        fail(p, "Expected a type name but found %s", found(p).text);
        return false;
    }
    *out = word_name(p);
    return out->text.data != NULL;
}

/* A qualified catalog or template name. A quoted last segment permits names
 * with spaces; whether a namespace exists is decided later. */
static flow_ast_type_name_t type_name(parser_t *p)
{
    struct {
        flow_ast_name_t *items;
        size_t count, capacity;
    } segments = {0};
    flow_ast_name_t leaf = {0};
    bool quoted = p->lex.kind == FLOW_TOKEN_STRING;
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
        quoted = p->lex.kind == FLOW_TOKEN_STRING;
        have = type_segment(p, &leaf);
    }
    if (have)
        PUSH(p, segments, leaf);
    return (flow_ast_type_name_t){segments.items, segments.count};
}

/* ---- Statements -------------------------------------------------------- */

static flow_ast_block_t block(parser_t *p, unsigned depth);

static flow_ast_range_t range(parser_t *p)
{
    flow_ast_range_t r = {.start = selector(p, 0)};
    r.inclusive = p->lex.kind == FLOW_TOKEN_RANGE_INCLUSIVE;
    if (!take(p, FLOW_TOKEN_RANGE) && !take(p, FLOW_TOKEN_RANGE_INCLUSIVE))
        fail(p, "Expected '..' or '..=' but found %s", found(p).text);
    r.end = selector(p, 0);
    if (word(p, "step"))
        r.step = selector(p, 0);
    return r;
}

static flow_ast_stmt_t *statement(parser_t *p, unsigned depth)
{
    if (depth > BLOCK_DEPTH) {
        fail(p, "Statements are nested too deeply");
        return NULL;
    }
    size_t begin = p->lex.span.begin;
    flow_ast_stmt_t s = {0};
    if (word(p, "if")) {
        flow_ast_block_t *then, *otherwise;
        bool *has_else;
        if (word(p, "let")) {
            s.kind = FLOW_STMT_IF_LET;
            if (word(p, "Err"))
                s.as.if_let.err = true;
            else if (!word(p, "Ok"))
                fail(p, "Expected Ok or Err but found %s", found(p).text);
            need(p, '(');
            binding_name(p, &s.as.if_let.name);
            need(p, ')');
            need(p, '=');
            s.as.if_let.value = selector(p, 0);
            then = &s.as.if_let.then;
            otherwise = &s.as.if_let.otherwise;
            has_else = &s.as.if_let.has_else;
        } else {
            s.kind = FLOW_STMT_IF;
            need(p, '(');
            s.as.branch.condition = selector(p, 0);
            need(p, ')');
            then = &s.as.branch.then;
            otherwise = &s.as.branch.otherwise;
            has_else = &s.as.branch.has_else;
        }
        *then = block(p, depth + 1);
        if (word(p, "else")) {
            *has_else = true;
            if (at_word(p, "if")) {
                flow_ast_stmt_t *nested = statement(p, depth + 1);
                flow_ast_stmt_t **items = nested ? allocate(p, sizeof(*items)) : NULL;
                if (items) {
                    items[0] = nested;
                    *otherwise = (flow_ast_block_t){items, 1};
                }
            } else
                *otherwise = block(p, depth + 1);
        }
    } else if (word(p, "update")) {
        s.kind = FLOW_STMT_UPDATE;
        s.as.update = block(p, depth + 1);
    } else if (word(p, "case")) {
        s.kind = FLOW_STMT_CASE;
        need(p, '(');
        s.as.select.value = selector(p, 0);
        need(p, ')');
        struct {
            flow_ast_case_arm_t *items;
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
                flow_ast_expr_t **items;
                size_t count, capacity;
            } labels = {0};
            do {
                flow_ast_expr_t *label = selector(p, 0);
                if (label)
                    PUSH(p, labels, label);
            } while (take(p, ','));
            need(p, ':');
            flow_ast_case_arm_t arm = {labels.items, labels.count, block(p, depth + 1)};
            PUSH(p, arms, arm);
        }
        need(p, '}');
        s.as.select.arms = arms.items;
        s.as.select.arm_count = arms.count;
    } else if (word(p, "for")) {
        s.kind = FLOW_STMT_FOR;
        identifier(p, &s.as.loop.name);
        need_word(p, "in");
        s.as.loop.range = range(p);
        s.as.loop.body = block(p, depth + 1);
    } else if (word(p, "emit")) {
        s.kind = FLOW_STMT_EMIT;
        s.as.emit = selector(p, 0);
        need(p, ';');
    } else if (word(p, "call")) {
        s.kind = FLOW_STMT_CALL;
        s.as.call = selector(p, 0);
        need(p, ';');
    } else if (word(p, "after")) {
        s.kind = FLOW_STMT_AFTER;
        identifier(p, &s.as.after.name);
        need(p, '(');
        s.as.after.duration = selector(p, 0);
        need(p, ')');
        s.as.after.body = block(p, depth + 1);
    } else if (at_word(p, "goto") || at_word(p, "cancel")) {
        s.kind = at_word(p, "goto") ? FLOW_STMT_GOTO : FLOW_STMT_CANCEL;
        advance(p);
        identifier(p, &s.as.target);
        need(p, ';');
    } else if (word(p, "return")) {
        s.kind = FLOW_STMT_RETURN;
        need(p, ';');
    } else if (word(p, "let")) {
        s.kind = FLOW_STMT_LET;
        binding_name(p, &s.as.let.name);
        if (take(p, ':'))
            identifier(p, &s.as.let.type);
        need(p, '=');
        s.as.let.value = selector(p, 0);
        need(p, ';');
    } else {
        s.kind = FLOW_STMT_ASSIGN;
        identifier(p, &s.as.assign.name);
        if (p->lex.kind == FLOW_TOKEN_COMPOUND_ASSIGN) {
            s.as.assign.compound = *token_text(p);
            advance(p);
        } else
            need(p, '=');
        s.as.assign.value = selector(p, 0);
        need(p, ';');
    }
    flow_ast_stmt_t *out = allocate(p, sizeof(*out));
    if (out) {
        *out = s;
        out->span = span_from(p, begin);
    }
    return out;
}

static flow_ast_block_t block(parser_t *p, unsigned depth)
{
    struct {
        flow_ast_stmt_t **items;
        size_t count, capacity;
    } body = {0};
    if (!need(p, '{'))
        return (flow_ast_block_t){0};
    while (!p->failed && p->lex.kind != '}') {
        flow_ast_stmt_t *s = statement(p, depth);
        if (s)
            PUSH(p, body, s);
    }
    need(p, '}');
    return (flow_ast_block_t){body.items, body.count};
}

/* ---- Declarations inside a graph --------------------------------------- */

static bool ref_object(const parser_t *p)
{
    return at_word(p, "node") || at_word(p, "graph") || at_word(p, "link") ||
           at_word(p, "parameter") || at_word(p, "object");
}

/* extern object name: Type = selector;  or  extern array name { column ... } */
static void external(parser_t *p, flow_ast_item_t *item)
{
    if (word(p, "object")) {
        item->kind = FLOW_ITEM_EXTERN_OBJECT;
        identifier(p, &item->as.extern_object.name);
        need(p, ':');
        identifier(p, &item->as.extern_object.type);
        need(p, '=');
        item->as.extern_object.value = selector(p, 0);
        need(p, ';');
        return;
    }
    item->kind = FLOW_ITEM_EXTERN_ARRAY;
    need_word(p, "array");
    identifier(p, &item->as.extern_array.name);
    struct {
        flow_ast_column_t *items;
        size_t count, capacity;
    } columns = {0};
    need(p, '{');
    while (!p->failed && p->lex.kind != '}') {
        flow_ast_column_t column = {0};
        need_word(p, "column");
        structural_name(p, &column.name);
        need(p, ':');
        identifier(p, &column.type);
        need(p, ';');
        PUSH(p, columns, column);
    }
    need(p, '}');
    item->as.extern_array.columns = columns.items;
    item->as.extern_array.column_count = columns.count;
}

static flow_ast_arguments_t type_arguments(parser_t *p, bool *present)
{
    if (!need(p, '('))
        return (flow_ast_arguments_t){0};
    flow_ast_arguments_t list = arguments(p, 0);
    need(p, ')');
    *present = true;
    return list;
}

static bool port_kind(const parser_t *p, flow_port_kind_t *lane)
{
    static const char *const words[] = {"in", "out", "local", "setting", "target"};
    for (size_t i = 0; i < sizeof(words) / sizeof(*words); i++)
        if (at_word(p, words[i])) {
            *lane = (flow_port_kind_t)i;
            return true;
        }
    return false;
}

/* `labels` is set inside the exact body of a node, whose port names are the
 * prototype's own and may hold any characters. */
static flow_ast_items_t items(parser_t *p, unsigned depth, bool labels)
{
    struct {
        flow_ast_item_t **items;
        size_t count, capacity;
    } list = {0};
    if (depth > BLOCK_DEPTH) {
        fail(p, "Graphs are nested too deeply");
        return (flow_ast_items_t){0};
    }
    if (!need(p, '{'))
        return (flow_ast_items_t){0};
    while (!p->failed && p->lex.kind != '}') {
        size_t begin = p->lex.span.begin;
        flow_ast_item_t item = {0};
        flow_port_kind_t lane;
        if (word(p, "fsm")) {
            item.kind = FLOW_ITEM_FSM;
            identifier(p, &item.as.fsm.name);
            need(p, '(');
            need_word(p, "initial");
            need(p, ':');
            identifier(p, &item.as.fsm.initial);
            need(p, ')');
            item.as.fsm.items = items(p, depth + 1, false);
        } else if (word(p, "state")) {
            item.kind = FLOW_ITEM_STATE;
            identifier(p, &item.as.graph.name);
            item.as.graph.items = items(p, depth + 1, false);
        } else if (at_word(p, "enter") || at_word(p, "exit")) {
            item.kind = at_word(p, "enter") ? FLOW_ITEM_ENTER : FLOW_ITEM_EXIT;
            advance(p);
            item.as.body = block(p, 0);
        } else if (word(p, "extern")) {
            external(p, &item);
        } else if (word(p, "replace")) {
            item.kind = FLOW_ITEM_REPLACE;
            identifier(p, &item.as.replace.old);
            need_word(p, "with");
            identifier(p, &item.as.replace.name);
            item.as.replace.body = block(p, 0);
        } else if (word(p, "reg")) {
            item.kind = FLOW_ITEM_REG;
            identifier(p, &item.as.variable.name);
            need(p, ':');
            identifier(p, &item.as.variable.type);
            if (take(p, '='))
                item.as.variable.value = selector(p, 0);
            need(p, ';');
        } else if (word(p, "lifecycle")) {
            item.kind = FLOW_ITEM_LIFECYCLE;
            need(p, '{');
            need_word(p, "start");
            need(p, ':');
            identifier(p, &item.as.lifecycle.start);
            need(p, ';');
            need_word(p, "stop");
            need(p, ':');
            identifier(p, &item.as.lifecycle.stop);
            need(p, ';');
            need(p, '}');
        } else if (word(p, "on")) {
            item.kind = FLOW_ITEM_HANDLER;
            identifier(p, &item.as.handler.name);
            need(p, '(');
            item.as.handler.event = selector(p, 0);
            need(p, ')');
            item.as.handler.body = block(p, 0);
        } else if (word(p, "const")) {
            item.kind = FLOW_ITEM_CONST;
            identifier(p, &item.as.variable.name);
            if (take(p, ':')) {
                if (p->lex.kind != FLOW_TOKEN_IDENTIFIER)
                    fail(p, "Expected a type name but found %s", found(p).text);
                else
                    item.as.variable.type = word_name(p);
            }
            need(p, '=');
            item.as.variable.value = selector(p, 0);
            need(p, ';');
        } else if (word(p, "generate")) {
            item.kind = FLOW_ITEM_GENERATE;
            identifier(p, &item.as.generate.name);
            need_word(p, "for");
            identifier(p, &item.as.generate.variable);
            need_word(p, "in");
            item.as.generate.range = range(p);
            item.as.generate.items = items(p, depth + 1, false);
        } else if (word(p, "ref")) {
            item.kind = FLOW_ITEM_REF;
            if (ref_object(p)) {
                fail(p, "A reference is written 'ref name: kind = selector;'");
                break;
            }
            structural_name(p, &item.as.ref.name);
            unscoped(p, item.as.ref.name);
            need(p, ':');
            if (p->failed)
                break;
            if (!ref_object(p)) {
                fail(p, "Expected node, graph, link, parameter or object but found %s",
                     found(p).text);
                break;
            }
            item.as.ref.object = word_name(p);
            bool assigned = false;
            if (take(p, '<')) {
                item.as.ref.type = type_name(p);
                /* 'node<Nop>=' lexes its closing angle and '=' as one '>='. */
                assigned = take(p, FLOW_TOKEN_GREATER_EQUAL);
                if (!assigned)
                    need(p, '>');
            }
            if (!assigned)
                need(p, '=');
            item.as.ref.selector = selector(p, 0);
            need(p, ';');
        } else if (word(p, "delete")) {
            if (word(p, "region")) {
                item.kind = FLOW_ITEM_DELETE_REGION;
                if (string(p, &item.as.remove) &&
                    (!item.as.remove.text.size || has_nul(item.as.remove.text)))
                    fail_at(p, item.as.remove.span, "A region name cannot be empty or contain NUL");
            } else {
                item.kind = FLOW_ITEM_DELETE;
                structural_name(p, &item.as.remove);
            }
            need(p, ';');
        } else if (word(p, "connect")) {
            item.kind = FLOW_ITEM_CONNECT;
            item.as.connect.from = selector(p, 0);
            need(p, '-');
            need(p, '>');
            item.as.connect.to = selector(p, 0);
            need(p, ';');
        } else if (word(p, "graph")) {
            item.kind = FLOW_ITEM_GRAPH;
            structural_name(p, &item.as.graph.name);
            unscoped(p, item.as.graph.name);
            item.as.graph.items = items(p, depth + 1, false);
        } else if (word(p, "node")) {
            item.kind = FLOW_ITEM_NODE;
            structural_name(p, &item.as.node.name);
            unscoped(p, item.as.node.name);
            need(p, ':');
            item.as.node.type = type_name(p);
            if (p->lex.kind == '(')
                item.as.node.arguments = type_arguments(p, &item.as.node.has_arguments);
            if (!take(p, ';')) {
                if (!word(p, "exact")) {
                    if (p->lex.kind == '{')
                        fail(p, "A node body is written 'node name: Prototype exact { ... }'");
                    else
                        fail(p, "Expected ';' or 'exact' but found %s", found(p).text);
                    break;
                }
                item.as.node.exact = true;
                item.as.node.body = items(p, depth + 1, true);
            }
        } else if (port_kind(p, &lane)) {
            advance(p);
            item.kind = FLOW_ITEM_PORT;
            item.as.port.lane = lane;
            /* A quoted port label may be empty; an identifier label may not. */
            bool have = p->lex.kind == FLOW_TOKEN_STRING ? string(p, &item.as.port.name)
                                                         : structural_name(p, &item.as.port.name);
            if (have && has_nul(item.as.port.name.text))
                fail_at(p, item.as.port.name.span, "A port name cannot contain NUL");
            if (have && !labels)
                unscoped(p, item.as.port.name);
            need(p, ':');
            if (word(p, "pulse")) {
                item.as.port.pulse = true;
                if (lane != FLOW_PORT_IN && lane != FLOW_PORT_OUT)
                    fail_at(p, span_from(p, begin), "Only in and out ports can carry a pulse");
            } else {
                structural_name(p, &item.as.port.type);
                if (take(p, '='))
                    item.as.port.value = selector(p, 0);
            }
            need(p, ';');
        } else {
            /* Words the language reserves for declarations it does not have yet. */
            if (p->lex.kind == FLOW_TOKEN_IDENTIFIER &&
                flow_reserved_word(token_text(p), token_size(p)))
                unsupported(p, "%s declarations are not enabled here", found(p).text);
            else
                fail(p, "Expected a declaration but found %s", found(p).text);
            break;
        }
        flow_ast_item_t *out = allocate(p, sizeof(*out));
        if (out) {
            *out = item;
            out->span = span_from(p, begin);
            PUSH(p, list, out);
        }
    }
    need(p, '}');
    return (flow_ast_items_t){list.items, list.count};
}

/* ---- Top-level declarations -------------------------------------------- */

static const flow_ast_value_t *attribute(const flow_ast_root_t *root, const char *name)
{
    for (size_t i = 0; i < root->attribute_count; i++)
        if (!strcmp(root->attributes[i].name.text.data, name))
            return root->attributes[i].value;
    return NULL;
}

/* @[file_id = 7, base_sha256 = "..."] before a declaration. */
static bool attributes(parser_t *p, flow_ast_root_t *root)
{
    struct {
        flow_ast_attribute_t *items;
        size_t count, capacity;
    } list = {0};
    if (!need(p, '['))
        return false;
    while (!p->failed) {
        flow_ast_attribute_t a = {0};
        bool have = identifier(p, &a.name);
        root->attributes = list.items;
        root->attribute_count = list.count;
        if (!have)
            break;
        if (strcmp(a.name.text.data, "file_id") && strcmp(a.name.text.data, "base_sha256")) {
            fail_at(p, a.name.span, "Unknown attribute '%s'", a.name.text.data);
            break;
        }
        if (attribute(root, a.name.text.data)) {
            fail_at(p, a.name.span, "Duplicate attribute '%s'", a.name.text.data);
            break;
        }
        if (!need(p, '='))
            break;
        a.value = value(p, 0);
        if (!a.value)
            break;
        PUSH(p, list, a);
        if (!take(p, ','))
            break;
    }
    root->attributes = list.items;
    root->attribute_count = list.count;
    return need(p, ']');
}

static void constant(parser_t *p, flow_ast_root_t *root)
{
    root->kind = FLOW_ROOT_CONST;
    identifier(p, &root->name);
    if (take(p, ':')) {
        if (p->lex.kind != FLOW_TOKEN_IDENTIFIER)
            fail(p, "Expected a type name but found %s", found(p).text);
        else
            root->as.constant.type = word_name(p);
    }
    need(p, '=');
    root->as.constant.value = selector(p, 0);
    need(p, ';');
}

static void module(parser_t *p, flow_ast_root_t *root)
{
    root->kind = FLOW_ROOT_MODULE;
    identifier(p, &root->name);
    need(p, '(');
    struct {
        flow_ast_parameter_t *items;
        size_t count, capacity;
    } parameters = {0};
    while (!p->failed && p->lex.kind != ')') {
        flow_ast_parameter_t parameter = {0};
        identifier(p, &parameter.name);
        need(p, ':');
        if (p->lex.kind != FLOW_TOKEN_IDENTIFIER)
            fail(p, "Expected a type name but found %s", found(p).text);
        else
            parameter.type = word_name(p);
        if (take(p, '='))
            parameter.fallback = selector(p, 0);
        PUSH(p, parameters, parameter);
        if (!take(p, ','))
            break;
    }
    need(p, ')');
    root->as.module.parameters = parameters.items;
    root->as.module.parameter_count = parameters.count;
    root->as.module.items = items(p, 0, false);
}

/* The raw records of an anchored script: raw kind symbol = { ... }; */
static bool records(parser_t *p, flow_ast_root_t *root)
{
    struct {
        flow_ast_record_t *items;
        size_t count, capacity;
    } list = {0};
    if (!need(p, '{'))
        return false;
    while (!p->failed && p->lex.kind != '}') {
        flow_ast_record_t record = {0};
        if (!need_word(p, "raw"))
            return false;
        if (p->lex.kind != FLOW_TOKEN_IDENTIFIER) {
            fail(p, "Expected a raw record kind but found %s", found(p).text);
            return false;
        }
        bool self = at_word(p, "self");
        bool known = self || at_word(p, "behavior") || at_word(p, "io") ||
                     at_word(p, "parameter") || at_word(p, "operation") || at_word(p, "link");
        if (!known) {
            fail(p, "Expected self, behavior, io, parameter, operation or link but found %s",
                 found(p).text);
            return false;
        }
        record.object = word_name(p);
        if (self)
            record.symbol = record.object;
        else if (!identifier(p, &record.symbol))
            return false;
        if (!need(p, '='))
            return false;
        for (size_t i = 0; i < list.count; i++)
            if (list.items[i].symbol.text.size == record.symbol.text.size &&
                !memcmp(list.items[i].symbol.text.data, record.symbol.text.data,
                        record.symbol.text.size))
                fail_at(p, record.symbol.span, "Duplicate raw record '%s'", record.symbol.text.data);
        if (p->lex.kind != '{') {
            fail(p, "Expected a record but found %s", found(p).text);
            return false;
        }
        record.data = value(p, 0);
        if (!record.data || !need(p, ';'))
            return false;
        PUSH(p, list, record);
    }
    root->as.script.records = list.items;
    root->as.script.record_count = list.count;
    return need(p, '}');
}

/* complete script Name on owner ...; false abandons the declaration. */
static bool script(parser_t *p, flow_ast_root_t *root)
{
    const flow_ast_value_t *anchor = attribute(root, "file_id"),
                           *hash = attribute(root, "base_sha256");
    bool anchored = anchor || hash;
    if (anchored) {
        if (!anchor || anchor->kind != FLOW_VALUE_UNSIGNED || !anchor->as.unsigned_integer ||
            !hash || hash->kind != FLOW_VALUE_STRING || hash->as.text.size != 64) {
            fail_at(p, (anchor ? anchor : hash)->span,
                    "An anchored script needs a positive file_id and a 64-digit base_sha256");
            return false;
        }
        for (size_t i = 0; i < 64; i++)
            if (!isxdigit((unsigned char)hash->as.text.data[i]))
                fail_at(p, hash->span, "base_sha256 must be hexadecimal");
    }
    if (p->failed)
        return false;
    if (!identifier(p, &root->name) || !need_word(p, "on"))
        return false;
    size_t begin = p->lex.span.begin;
    uint64_t owner = 0;
    if (!word(p, "none")) {
        if (!need_word(p, "object") || !need(p, '(') || !need_word(p, "file_id") || !need(p, '('))
            return false;
        flow_span_t digits = p->lex.span;
        if (!integer(p, &owner) || !need(p, ')') || !need(p, ')'))
            return false;
        if (!anchored && !owner) {
            fail_at(p, digits, "The owner's file ID must be positive; write 'none' for no owner");
            return false;
        }
    }
    flow_ast_value_t *file_id = new_value(p, FLOW_VALUE_UNSIGNED, begin);
    if (!file_id)
        return false;
    file_id->as.unsigned_integer = owner;
    root->as.script.owner = file_id;
    if (anchored) {
        root->kind = FLOW_ROOT_EXACT_SCRIPT;
        return records(p, root);
    }
    if (take(p, '=')) {
        bool present = false;
        root->kind = FLOW_ROOT_INSTANCE;
        root->as.script.type = type_name(p);
        root->as.script.arguments = type_arguments(p, &present);
        need(p, ';');
    } else {
        root->kind = FLOW_ROOT_SCRIPT;
        root->as.script.items = items(p, 0, false);
    }
    return true;
}

static bool root(parser_t *p, flow_ast_root_t *out)
{
    size_t start = p->lex.span.begin;
    bool annotated = take(p, '@');
    if (annotated && !attributes(p, out))
        return false;
    if (word(p, "extern")) {
        if (annotated)
            fail_at(p, span_from(p, start), "An extern declaration cannot have attributes");
        out->kind = FLOW_ROOT_EXTERN;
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
        flow_ast_name_t path_text = {0};
        out->kind = FLOW_ROOT_IMPORT;
        string(p, &path_text);
        out->as.import_path = path_text.text;
        need_word(p, "as");
        identifier(p, &out->name);
        need(p, ';');
        return true;
    }
    if (word(p, "module")) {
        module(p, out);
        return true;
    }
    if (word(p, "const")) {
        constant(p, out);
        return true;
    }
    if (word(p, "overlay")) {
        if (!identifier(p, &out->name) || !need_word(p, "on"))
            return false;
        out->kind = FLOW_ROOT_OVERLAY;
        out->as.overlay.selector = selector(p, 0);
        out->as.overlay.items = items(p, 0, false);
        return true;
    }
    if (!at_word(p, "complete")) {
        fail(p, "Expected a declaration but found %s", found(p).text);
        return false;
    }
    advance(p);
    return need_word(p, "script") && script(p, out);
}

static flow_ast_t *parse(flow_source_t source, flow_diagnostics_t *diagnostics, bool scoped)
{
    flow_arena_t arena = {0};
    flow_ast_t *ast = flow_arena_alloc(&arena, sizeof(*ast));
    flow_text_t text = flow_arena_text(&arena, source.text, source.size);
    if (!ast || !text.data) {
        flow_diagnostics_add(diagnostics, FLOW_DIAGNOSTIC_MEMORY, NULL, (flow_span_t){0}, "Out of memory");
        flow_arena_release(&arena);
        return NULL;
    }
    /* The tree keeps its own copy of the text so that spans stay meaningful. */
    ast->source = (flow_source_t){source.path, text.data, text.size};
    parser_t p = {.arena = &arena, .diagnostics = diagnostics, .scoped = scoped};
    flow_lexer_start(&p.lex, ast->source);
    if (p.lex.error)
        fail(&p, p.lex.error);
    struct {
        flow_ast_root_t **items;
        size_t count, capacity;
    } roots = {0};
    while (!p.failed && p.lex.kind != FLOW_TOKEN_END) {
        size_t begin = p.lex.span.begin;
        flow_ast_root_t *declaration = allocate(&p, sizeof(*declaration));
        if (!declaration || !root(&p, declaration))
            break;
        declaration->span = span_from(&p, begin);
        PUSH(&p, roots, declaration);
    }
    if (!p.failed && !roots.count)
        fail(&p, "The source has no declarations");
    if (p.failed || arena.failed) {
        if (!p.failed)
            flow_diagnostics_add(diagnostics, FLOW_DIAGNOSTIC_MEMORY, NULL, (flow_span_t){0},
                                 "Out of memory");
        flow_arena_release(&arena);
        return NULL;
    }
    ast->roots = roots.items;
    ast->root_count = roots.count;
    ast->arena = arena;
    return ast;
}

flow_ast_t *flow_ast_parse(flow_source_t source, flow_diagnostics_t *diagnostics)
{
    return parse(source, diagnostics, false);
}

flow_ast_t *flow_ast_parse_elaborated(flow_source_t source, flow_diagnostics_t *diagnostics)
{
    return parse(source, diagnostics, true);
}

void flow_ast_destroy(flow_ast_t *ast)
{
    if (!ast)
        return;
    flow_arena_t arena = ast->arena;
    flow_arena_release(&arena);
}
