#include "frontend.h"
#include <ctype.h>
#include <errno.h>
#include <float.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { TOKEN_TIME = 269 };

typedef struct parser {
    const char *begin, *p, *end, *token;
    char *text;
    int kind; /* 0=end, 256=identifier, 257=string, 258=integer */
    yyjson_mut_doc *doc;
    nemoflow_diagnostic_t *report;
    bool failed;
} parser_t;
static void syntax_error(parser_t *p, const char *message)
{
    if (p->failed)
        return;
    p->failed = true;
    size_t line = 1, column = 1;
    for (const char *s = p->begin; s < p->token; s++) {
        if (*s == '\n') {
            line++;
            column = 1;
        } else
            column++;
    }
    if (p->report) {
        p->report->line = line;
        p->report->column = column;
    }
    nemoflow_status_t code =
        strstr(message, "E_FLOW_CAPABILITY") ? NEMOFLOW_UNSUPPORTED : NEMOFLOW_INVALID_ARGUMENT;
    (void)flow_core_error(p->report, code, "%s %zu:%zu: %s",
                     code == NEMOFLOW_UNSUPPORTED ? "E_FLOW_CAPABILITY" : "E_FLOW_SYNTAX", line,
                     column, message);
}
static void next(parser_t *p)
{
    free(p->text);
    p->text = NULL;
    for (;;) {
        while (p->p < p->end && isspace((unsigned char)*p->p))
            p->p++;
        p->token = p->p;
        if (p->end - p->p >= 2 && p->p[0] == '/' && p->p[1] == '/') {
            while (p->p < p->end && *p->p != '\n')
                p->p++;
        } else if (p->end - p->p >= 2 && p->p[0] == '/' && p->p[1] == '*') {
            p->p += 2;
            while (p->end - p->p >= 2 && !(p->p[0] == '*' && p->p[1] == '/'))
                p->p++;
            if (p->end - p->p < 2) {
                syntax_error(p, "Unterminated comment");
                p->kind = 0;
                return;
            }
            p->p += 2;
        } else
            break;
    }
    p->token = p->p;
    if (p->p == p->end) {
        p->kind = 0;
        return;
    }
    unsigned char ch = (unsigned char)*p->p++;
    if (isalpha(ch) || ch == '_') {
        while (p->p < p->end && (isalnum((unsigned char)*p->p) || *p->p == '_'))
            p->p++;
        p->kind = 256;
    } else if (isdigit(ch)) {
        if (ch == '0' && p->p < p->end && *p->p == 'x') {
            p->p++;
            while (p->p < p->end && isxdigit((unsigned char)*p->p))
                p->p++;
        } else
            while (p->p < p->end && isdigit((unsigned char)*p->p))
                p->p++;
        p->kind = 258;
        if (!(p->end - p->token >= 2 && p->token[0] == '0' &&
              (p->token[1] == 'x' || p->token[1] == 'X'))) {
            if (p->p < p->end && *p->p == '.' && !(p->p + 1 < p->end && p->p[1] == '.')) {
                p->kind = 259;
                p->p++;
                while (p->p < p->end && isdigit((unsigned char)*p->p))
                    p->p++;
            }
            if (p->p < p->end && (*p->p == 'e' || *p->p == 'E')) {
                p->kind = 259;
                p->p++;
                if (p->p < p->end && (*p->p == '+' || *p->p == '-'))
                    p->p++;
                while (p->p < p->end && isdigit((unsigned char)*p->p))
                    p->p++;
            }
            size_t suffix = p->end - p->p >= 2 && p->p[0] == 'm' && p->p[1] == 's' ? 2
                            : p->p < p->end && *p->p == 's'                        ? 1
                                                                                   : 0;
            if (suffix && (p->p + suffix == p->end ||
                           (!isalnum((unsigned char)p->p[suffix]) && p->p[suffix] != '_'))) {
                p->kind = TOKEN_TIME;
                p->p += suffix;
            }
        }
    } else if (ch == '"') {
        bool closed = false;
        while (p->p < p->end) {
            char c = *p->p++;
            if (c == '"') {
                closed = true;
                break;
            }
            if (c == '\\' && p->p < p->end)
                p->p++;
        }
        if (!closed) {
            syntax_error(p, "Unterminated string");
            p->kind = 0;
            return;
        }
        p->kind = 257;
    } else {
        p->kind = ch;
        if (p->p < p->end) {
            if (ch == '.' && *p->p == '.') {
                p->p++;
                p->kind = 260;
                if (p->p < p->end && *p->p == '=') {
                    p->p++;
                    p->kind = 261;
                }
            } else if ((ch == '=' || ch == '!' || ch == '<' || ch == '>') && *p->p == '=') {
                p->p++;
                p->kind = ch == '=' ? 262 : ch == '!' ? 263 : ch == '<' ? 264 : 265;
            } else if ((ch == '&' || ch == '|') && *p->p == ch) {
                p->p++;
                p->kind = ch == '&' ? 266 : 267;
            } else if (ch && strchr("+-*/%", ch) && *p->p == '=') {
                p->p++;
                p->kind = 268;
            }
        }
        return;
    }
    size_t n = (size_t)(p->p - p->token);
    p->text = malloc(n + 1);
    if (!p->text) {
        syntax_error(p, "Out of memory");
        return;
    }
    memcpy(p->text, p->token, n);
    p->text[n] = 0;
}
static bool take(parser_t *p, int kind)
{
    if (!p->failed && p->kind == kind) {
        next(p);
        return true;
    }
    return false;
}
static bool need(parser_t *p, int kind)
{
    if (take(p, kind))
        return true;
    syntax_error(p, "Unexpected token in Level 0 syntax");
    return false;
}
static bool word(parser_t *p, const char *s)
{
    if (p->kind == 256 && p->text && strcmp(p->text, s) == 0) {
        next(p);
        return true;
    }
    return false;
}
static bool need_word(parser_t *p, const char *s)
{
    if (word(p, s))
        return true;
    syntax_error(p, "E_FLOW_CAPABILITY: expected a Phase 1A raw structure declaration");
    return false;
}
static yyjson_mut_val *string_value(parser_t *p)
{
    if (p->failed)
        return NULL;
    if (p->kind != 257) {
        syntax_error(p, "Expected a JSON string");
        return NULL;
    }
    yyjson_doc *s = yyjson_read(p->text, strlen(p->text), 0);
    yyjson_mut_val *v = s ? yyjson_val_mut_copy(p->doc, yyjson_doc_get_root(s)) : NULL;
    yyjson_doc_free(s);
    if (!v)
        syntax_error(p, "Invalid string escape or encoding");
    next(p);
    return v;
}
static yyjson_mut_val *integer(parser_t *p)
{
    bool negative = take(p, '-');
    if (p->kind != 258 || !p->text) {
        syntax_error(p, "Expected integer");
        return NULL;
    }
    const char *s = p->text;
    int base = 10;
    if (s[0] == '0' && (s[1] == 'x')) {
        s += 2;
        base = 16;
    }
    if (!*s) {
        syntax_error(p, "Invalid integer");
        return NULL;
    }
    errno = 0;
    char *end = NULL;
    unsigned long long n = strtoull(s, &end, base);
    if (errno || !end || *end || n > UINT32_MAX || (negative && n > 2147483648ULL)) {
        syntax_error(p, "Integer outside exact 32-bit field range");
        return NULL;
    }
    yyjson_mut_val *v =
        negative ? yyjson_mut_sint(p->doc, -(int64_t)n) : yyjson_mut_uint(p->doc, (uint64_t)n);
    next(p);
    return v;
}
static yyjson_mut_val *value(parser_t *p, unsigned depth)
{
    if (p->failed)
        return NULL;
    if (depth > 256) {
        syntax_error(p, "Record nesting limit exceeded");
        return NULL;
    }
    if (p->kind == TOKEN_TIME || p->kind == 259 || p->kind == '-') {
        bool negative = take(p, '-');
        if (p->kind == TOKEN_TIME) {
            char *end = NULL;
            errno = 0;
            double amount = strtod(p->text, &end);
            bool valid = !errno && end != p->text && end[-1] != '.' &&
                         (!strcmp(end, "ms") || !strcmp(end, "s"));
            double ms = valid && *end == 's' ? amount * 1000.0 : amount;
            if (!valid || !isfinite(ms) || ms > FLT_MAX || (ms && (float)ms == 0.0f)) {
                syntax_error(p, "Time literal must fit finite binary32 milliseconds");
                return NULL;
            }
            yyjson_mut_val *v = yyjson_mut_obj(p->doc);
            yyjson_mut_obj_add_real(p->doc, v, "$time", negative ? -ms : ms);
            next(p);
            return v;
        }
        if (p->kind != 259) {
            if (!negative)
                return integer(p);
            yyjson_mut_val *v = integer(p);
            if (v) {
                uint64_t n = yyjson_mut_get_uint(v);
                if (n > 2147483648ULL)
                    syntax_error(p, "Integer outside exact 32-bit field range");
                return yyjson_mut_sint(p->doc, -(int64_t)n);
            }
            return v;
        }
        char *end = NULL;
        errno = 0;
        double x = strtod(p->text, &end);
        if (errno || !end || *end || !isfinite(x)) {
            syntax_error(p, "Invalid finite real literal");
            return NULL;
        }
        next(p);
        return yyjson_mut_real(p->doc, negative ? -x : x);
    }
    if (p->kind == 258)
        return integer(p);
    if (p->kind == 257)
        return string_value(p);
    if (word(p, "true"))
        return yyjson_mut_true(p->doc);
    if (word(p, "false"))
        return yyjson_mut_false(p->doc);
    if (word(p, "none"))
        return yyjson_mut_null(p->doc);
    const char *tag = NULL;
    const char *literal_start = p->token;
    const char *prefix_end = p->p;
    if (word(p, "bytes"))
        tag = "$bytes";
    else if (word(p, "guid"))
        tag = "$guid";
    if (tag) {
        if (p->failed)
            return NULL;
        if (p->token != prefix_end || p->kind != 257 || !p->text || strchr(p->text, '\\')) {
            syntax_error(p, "bytes/GUID literals require adjacent, unescaped hexadecimal text");
            return NULL;
        }
        yyjson_mut_val *s = string_value(p);
        if (!s)
            return NULL;
        size_t n = yyjson_mut_get_len(s);
        const char *text = yyjson_mut_get_str(s);
        bool valid = tag[1] == 'b' ? (n % 2 == 0) : (n == 17 && text[8] == '-');
        for (size_t i = 0; valid && i < n; i++) {
            if (tag[1] == 'g' && i == 8)
                continue;
            valid = isxdigit((unsigned char)text[i]) != 0;
        }
        if (!valid) {
            p->token = literal_start;
            syntax_error(p, "Invalid bytes/GUID literal");
            return NULL;
        }
        char *lower = malloc(n + 1);
        if (!lower) {
            syntax_error(p, "Out of memory");
            return NULL;
        }
        for (size_t i = 0; i < n; i++)
            lower[i] = (char)tolower((unsigned char)text[i]);
        lower[n] = 0;
        yyjson_mut_val *o = yyjson_mut_obj(p->doc);
        bool ok = o && yyjson_mut_obj_add_strcpy(p->doc, o, tag, lower);
        free(lower);
        return ok ? o : NULL;
    }
    if (take(p, '[')) {
        yyjson_mut_val *a = yyjson_mut_arr(p->doc);
        while (!p->failed && p->kind != ']') {
            yyjson_mut_val *v = value(p, depth + 1);
            if (!v || !yyjson_mut_arr_append(a, v)) {
                syntax_error(p, "Invalid array");
                return NULL;
            }
            if (!take(p, ','))
                break;
        }
        return need(p, ']') ? a : NULL;
    }
    if (take(p, '{')) {
        yyjson_mut_val *o = yyjson_mut_obj(p->doc);
        while (!p->failed && p->kind != '}') {
            yyjson_mut_val *key = NULL;
            if (p->kind == 256) {
                key = yyjson_mut_strcpy(p->doc, p->text);
                next(p);
            } else if (p->kind == 257)
                key = string_value(p);
            else {
                syntax_error(p, "Expected record key");
                break;
            }
            const char *name = yyjson_mut_get_str(key);
            if (!name || !*name || *name == '$' || strlen(name) != yyjson_mut_get_len(key) ||
                yyjson_mut_obj_get(o, name)) {
                syntax_error(p, "Duplicate or reserved record key");
                break;
            }
            if (!need(p, ':'))
                break;
            yyjson_mut_val *v = value(p, depth + 1);
            if (!v || !yyjson_mut_obj_add(o, key, v)) {
                syntax_error(p, "Invalid record");
                break;
            }
            if (!take(p, ','))
                break;
        }
        return need(p, '}') ? o : NULL;
    }
    syntax_error(p, "E_FLOW_CAPABILITY: expression is outside Phase 1A exact records");
    return NULL;
}
static bool reserved_name(const char *name)
{
    static const char *reserved[] = {
        "module",    "complete", "script",   "overlay", "on",     "extern",    "object",
        "parameter", "column",   "in",       "out",     "const",  "reg",       "local",
        "setting",   "this",     "pulse",    "wire",    "graph",  "node",      "operation",
        "raw",       "io",       "behavior", "connect", "link",   "expose",    "as",
        "ref",       "delete",   "region",   "replace", "with",   "lifecycle", "generate",
        "for",       "step",     "let",      "update",  "if",     "else",      "case",
        "default",   "call",     "emit",     "after",   "cancel", "goto",      "return",
        "fsm",       "state",    "enter",    "exit",    "true",   "false",     "none",
        "_"};
    for (size_t i = 0; i < sizeof(reserved) / sizeof(*reserved); i++)
        if (!strcmp(name, reserved[i]))
            return true;
    return false;
}
static yyjson_mut_val *identifier(parser_t *p)
{
    if (p->failed)
        return NULL;
    if (p->kind != 256) {
        syntax_error(p, "Expected identifier");
        return NULL;
    }
    if (reserved_name(p->text)) {
        syntax_error(p, "Reserved word cannot be a declaration name");
        return NULL;
    }
    yyjson_mut_val *v = yyjson_mut_strcpy(p->doc, p->text);
    next(p);
    return v;
}
/* Static expressions share the existing selector nodes at their leaves. */
static yyjson_mut_val *expression(parser_t *, unsigned, int);
static yyjson_mut_val *selector(parser_t *p, unsigned depth)
{
    return expression(p, depth, 0);
}
static yyjson_mut_val *primary(parser_t *p, unsigned depth)
{
    if (p->failed)
        return NULL;
    if (depth > 64) {
        syntax_error(p, "Static expression nesting limit exceeded");
        return NULL;
    }
    if (p->kind == '!' || p->kind == '+' || p->kind == '-') {
        if (p->kind == '-') {
            const char *q = p->p;
            while (q < p->end && isspace((unsigned char)*q))
                q++;
            if (q < p->end && isdigit((unsigned char)*q))
                return value(p, 0);
        }
        char op[2] = {(char)p->kind, 0};
        next(p);
        yyjson_mut_val *v = yyjson_mut_obj(p->doc);
        yyjson_mut_obj_add_str(p->doc, v, "expr", "unary");
        yyjson_mut_obj_add_strcpy(p->doc, v, "op", op);
        yyjson_mut_obj_add_val(p->doc, v, "value", expression(p, depth + 1, 7));
        return v;
    }
    if (take(p, '(')) {
        yyjson_mut_val *v = selector(p, depth + 1);
        need(p, ')');
        return v;
    }
    if (take(p, '[')) {
        yyjson_mut_val *v = yyjson_mut_arr(p->doc);
        while (!p->failed && p->kind != ']') {
            yyjson_mut_arr_append(v, selector(p, depth + 1));
            if (!take(p, ','))
                break;
        }
        need(p, ']');
        return v;
    }
    if (p->kind == 258 || p->kind == 259 || p->kind == TOKEN_TIME || p->kind == '{' ||
        (p->kind == 256 &&
         (!strcmp(p->text, "true") || !strcmp(p->text, "false") || !strcmp(p->text, "none") ||
          !strcmp(p->text, "bytes") || !strcmp(p->text, "guid"))))
        return value(p, 0);
    if (p->kind != 256 && p->kind != 257) {
        syntax_error(p, "Expected a static expression");
        return NULL;
    }
    bool quoted = p->kind == 257;
    yyjson_mut_val *name = quoted ? string_value(p) : yyjson_mut_strcpy(p->doc, p->text);
    if (!quoted)
        next(p);
    if (quoted && p->kind != '.')
        return name;
    yyjson_mut_val *o = yyjson_mut_obj(p->doc), *access = yyjson_mut_arr(p->doc);
    yyjson_mut_obj_add_val(p->doc, o, "name", name);
    for (;;) {
        if (take(p, '(')) {
            if (yyjson_mut_obj_get(o, "args")) {
                syntax_error(p, "Repeated calls are not static selectors");
                break;
            }
            yyjson_mut_val *args = yyjson_mut_arr(p->doc);
            while (!p->failed && p->kind != ')') {
                yyjson_mut_val *arg = selector(p, depth + 1);
                if (take(p, ':')) {
                    yyjson_mut_val *pair = yyjson_mut_obj(p->doc);
                    yyjson_mut_obj_add_val(p->doc, pair, "key", arg);
                    yyjson_mut_obj_add_val(p->doc, pair, "value", selector(p, depth + 1));
                    arg = pair;
                }
                yyjson_mut_arr_append(args, arg);
                if (!take(p, ','))
                    break;
            }
            need(p, ')');
            yyjson_mut_obj_add_val(p->doc, o, "args", args);
        } else if (take(p, '[')) {
            yyjson_mut_val *a = yyjson_mut_obj(p->doc);
            yyjson_mut_obj_add_val(p->doc, a, "index", selector(p, depth + 1));
            need(p, ']');
            yyjson_mut_arr_append(access, a);
        } else if (take(p, '.')) {
            if (p->kind != 256 && p->kind != 257) {
                syntax_error(p, "Expected selector member");
                break;
            }
            bool quoted_member = p->kind == 257;
            yyjson_mut_val *member =
                quoted_member ? string_value(p) : yyjson_mut_strcpy(p->doc, p->text);
            if (!quoted_member)
                next(p);
            const char *m = yyjson_mut_get_str(member);
            if (!m || !*m || strlen(m) != yyjson_mut_get_len(member)) {
                syntax_error(p, "Invalid selector member name");
                break;
            }
            if (!quoted_member &&
                (!strcmp(m, "in") || !strcmp(m, "out") || !strcmp(m, "pin") || !strcmp(m, "pout") ||
                 !strcmp(m, "local") || !strcmp(m, "setting") || !strcmp(m, "target")) &&
                take(p, '[')) {
                yyjson_mut_obj_add_val(p->doc, o, "port", member);
                yyjson_mut_obj_add_val(p->doc, o, "index", selector(p, depth + 1));
                need(p, ']');
                break;
            }
            yyjson_mut_val *a = yyjson_mut_obj(p->doc);
            yyjson_mut_obj_add_val(p->doc, a, "member", member);
            yyjson_mut_arr_append(access, a);
        } else
            break;
    }
    if (yyjson_mut_arr_size(access))
        yyjson_mut_obj_add_val(p->doc, o, "access", access);
    return o;
}
static int precedence(int k, const char **op)
{
    switch (k) {
    case 267:
        *op = "||";
        return 1;
    case 266:
        *op = "&&";
        return 2;
    case 262:
        *op = "==";
        return 3;
    case 263:
        *op = "!=";
        return 3;
    case '<':
        *op = "<";
        return 4;
    case '>':
        *op = ">";
        return 4;
    case 264:
        *op = "<=";
        return 4;
    case 265:
        *op = ">=";
        return 4;
    case '+':
        *op = "+";
        return 5;
    case '-':
        *op = "-";
        return 5;
    case '*':
        *op = "*";
        return 6;
    case '/':
        *op = "/";
        return 6;
    case '%':
        *op = "%";
        return 6;
    default:
        return -1;
    }
}
static yyjson_mut_val *expression(parser_t *p, unsigned depth, int minimum)
{
    yyjson_mut_val *left = primary(p, depth + 1);
    while (!p->failed) {
        const char *op = NULL;
        int level = precedence(p->kind, &op);
        /* A connection arrow is parsed by the statement, not subtraction. */
        if (p->kind == '-' && p->p < p->end && *p->p == '>')
            break;
        if (level < minimum)
            break;
        next(p);
        yyjson_mut_val *v = yyjson_mut_obj(p->doc);
        yyjson_mut_obj_add_str(p->doc, v, "expr", "binary");
        yyjson_mut_obj_add_str(p->doc, v, "op", op);
        yyjson_mut_obj_add_val(p->doc, v, "left", left);
        yyjson_mut_obj_add_val(p->doc, v, "right", expression(p, depth + 1, level + 1));
        left = v;
    }
    if (!minimum && take(p, '?')) {
        yyjson_mut_val *v = yyjson_mut_obj(p->doc);
        yyjson_mut_obj_add_str(p->doc, v, "expr", "conditional");
        yyjson_mut_obj_add_val(p->doc, v, "condition", left);
        yyjson_mut_obj_add_val(p->doc, v, "then", selector(p, depth + 1));
        need(p, ':');
        yyjson_mut_obj_add_val(p->doc, v, "else", selector(p, depth + 1));
        left = v;
    }
    return left;
}
static yyjson_mut_val *structural_name(parser_t *p)
{
    yyjson_mut_val *v = p->kind == 257 ? string_value(p) : identifier(p);
    const char *name = yyjson_mut_get_str(v);
    if (!name || !name[0] || memchr(name, 0, yyjson_mut_get_len(v)))
        syntax_error(p, "Invalid structural name");
    return v;
}
static yyjson_mut_val *type_segment(parser_t *p)
{
    if (p->kind == 257) {
        yyjson_mut_val *v = value(p, 0);
        const char *s = yyjson_mut_get_str(v);
        if (s && memchr(s, 0, yyjson_mut_get_len(v)))
            syntax_error(p, "Type name contains an embedded NUL");
        return v;
    }
    if (p->kind != 256) {
        syntax_error(p, "Expected a type name");
        return NULL;
    }
    yyjson_mut_val *v = yyjson_mut_strcpy(p->doc, p->text);
    next(p);
    return v;
}
/* A type is an ordinary qualified name; a quoted leaf permits catalog names
 * containing spaces. Namespace availability is a semantic capability check. */
static void type_name(parser_t *p, yyjson_mut_val *item)
{
    flow_buffer_t qualifier = {0};
    bool quoted = p->kind == 257;
    yyjson_mut_val *leaf = type_segment(p);
    if (yyjson_mut_get_str(leaf) && !strcmp(yyjson_mut_get_str(leaf), "prototype") &&
        p->kind == '<')
        syntax_error(p, "E_FLOW_CAPABILITY: explicit GUID prototype selection is not enabled");
    while (!p->failed && take(p, '.')) {
        if (quoted) {
            syntax_error(p, "A quoted type name must be the final segment");
            break;
        }
        const char *part = yyjson_mut_get_str(leaf);
        if (qualifier.size)
            flow_append(&qualifier, ".", 1);
        if (part)
            flow_append(&qualifier, part, strlen(part));
        quoted = p->kind == 257;
        leaf = type_segment(p);
    }
    if (qualifier.failed)
        syntax_error(p, "Out of memory");
    if (!p->failed) {
        yyjson_mut_obj_add_val(p->doc, item, "prototype", leaf);
        if (qualifier.size)
            yyjson_mut_obj_add_strcpy(p->doc, item, "qualifier", qualifier.data);
    }
    free(qualifier.data);
}
static void type_arguments(parser_t *p, yyjson_mut_val *item)
{
    if (!need(p, '('))
        return;
    yyjson_mut_val *args = yyjson_mut_arr(p->doc);
    while (!p->failed && p->kind != ')') {
        yyjson_mut_val *arg = selector(p, 0);
        if (take(p, ':')) {
            yyjson_mut_val *pair = yyjson_mut_obj(p->doc);
            yyjson_mut_obj_add_val(p->doc, pair, "key", arg);
            yyjson_mut_obj_add_val(p->doc, pair, "value", selector(p, 0));
            arg = pair;
        }
        yyjson_mut_arr_append(args, arg);
        if (!take(p, ','))
            break;
    }
    need(p, ')');
    yyjson_mut_obj_add_val(p->doc, item, "arguments", args);
}
static yyjson_mut_val *binding_name(parser_t *p)
{
    return word(p, "_") ? yyjson_mut_str(p->doc, "_") : identifier(p);
}
static const char *extern_declaration(parser_t *p, yyjson_mut_val *v)
{
    if (!word(p, "object"))
        return "extern_array";
    yyjson_mut_obj_add_val(p->doc, v, "name", identifier(p));
    need(p, ':');
    yyjson_mut_obj_add_val(p->doc, v, "type", identifier(p));
    need(p, '=');
    yyjson_mut_obj_add_val(p->doc, v, "value", selector(p, 0));
    need(p, ';');
    return "extern_object";
}
static void extern_array(parser_t *p, yyjson_mut_val *v)
{
    need_word(p, "array");
    yyjson_mut_obj_add_val(p->doc, v, "name", identifier(p));
    yyjson_mut_val *columns = yyjson_mut_arr(p->doc);
    yyjson_mut_obj_add_val(p->doc, v, "columns", columns);
    need(p, '{');
    while (!p->failed && p->kind != '}') {
        need_word(p, "column");
        yyjson_mut_val *column = yyjson_mut_obj(p->doc);
        yyjson_mut_obj_add_val(p->doc, column, "name", structural_name(p));
        need(p, ':');
        yyjson_mut_obj_add_val(p->doc, column, "type", identifier(p));
        need(p, ';');
        yyjson_mut_arr_append(columns, column);
    }
    need(p, '}');
}
static yyjson_mut_val *rtl_statements(parser_t *p, unsigned depth);
static yyjson_mut_val *rtl_statement(parser_t *p, unsigned depth)
{
    if (depth > 32) {
        syntax_error(p, "Synchronous RTL nesting limit exceeded");
        return NULL;
    }
    yyjson_mut_val *v = yyjson_mut_obj(p->doc);
    const char *kind;
    if (word(p, "if")) {
        kind = "if";
        if (word(p, "let")) {
            kind = "if_let";
            const char *pattern = word(p, "Ok") ? "Ok" : word(p, "Err") ? "Err" : NULL;
            if (!pattern)
                syntax_error(p, "Expected Ok or Err result pattern");
            else
                yyjson_mut_obj_add_str(p->doc, v, "pattern", pattern);
            need(p, '(');
            yyjson_mut_obj_add_val(p->doc, v, "name", binding_name(p));
            need(p, ')');
            need(p, '=');
            yyjson_mut_obj_add_val(p->doc, v, "value", selector(p, 0));
        } else {
            need(p, '(');
            yyjson_mut_obj_add_val(p->doc, v, "value", selector(p, 0));
            need(p, ')');
        }
        yyjson_mut_obj_add_val(p->doc, v, "body", rtl_statements(p, depth + 1));
        if (word(p, "else")) {
            yyjson_mut_val *alternative;
            if (p->kind == 256 && !strcmp(p->text, "if")) {
                alternative = yyjson_mut_arr(p->doc);
                yyjson_mut_arr_append(alternative, rtl_statement(p, depth + 1));
            } else
                alternative = rtl_statements(p, depth + 1);
            yyjson_mut_obj_add_val(p->doc, v, "else", alternative);
        }
    } else if (word(p, "update")) {
        kind = "update";
        yyjson_mut_obj_add_val(p->doc, v, "body", rtl_statements(p, depth + 1));
    } else if (word(p, "case")) {
        kind = "case";
        need(p, '(');
        yyjson_mut_obj_add_val(p->doc, v, "value", selector(p, 0));
        need(p, ')');
        yyjson_mut_val *arms = yyjson_mut_arr(p->doc);
        yyjson_mut_obj_add_val(p->doc, v, "arms", arms);
        need(p, '{');
        while (!p->failed && p->kind != '}') {
            if (word(p, "default")) {
                need(p, ':');
                yyjson_mut_obj_add_val(p->doc, v, "else", rtl_statements(p, depth + 1));
                break;
            }
            yyjson_mut_val *arm = yyjson_mut_obj(p->doc), *labels = yyjson_mut_arr(p->doc);
            do {
                yyjson_mut_arr_append(labels, selector(p, 0));
            } while (take(p, ','));
            need(p, ':');
            yyjson_mut_obj_add_val(p->doc, arm, "labels", labels);
            yyjson_mut_obj_add_val(p->doc, arm, "body", rtl_statements(p, depth + 1));
            yyjson_mut_arr_append(arms, arm);
        }
        need(p, '}');
    } else if (word(p, "for")) {
        kind = "for";
        yyjson_mut_obj_add_val(p->doc, v, "name", identifier(p));
        need_word(p, "in");
        yyjson_mut_obj_add_val(p->doc, v, "start", selector(p, 0));
        bool inclusive = p->kind == 261;
        if (!take(p, 260) && !take(p, 261))
            syntax_error(p, "A finite for requires .. or ..=");
        yyjson_mut_obj_add_bool(p->doc, v, "inclusive", inclusive);
        yyjson_mut_obj_add_val(p->doc, v, "end", selector(p, 0));
        if (word(p, "step"))
            yyjson_mut_obj_add_val(p->doc, v, "step", selector(p, 0));
        yyjson_mut_obj_add_val(p->doc, v, "body", rtl_statements(p, depth + 1));
    } else if (word(p, "emit")) {
        kind = "emit";
        yyjson_mut_val *target = selector(p, 0);
        if (yyjson_mut_obj_size(target) == 1 && yyjson_mut_obj_get(target, "name"))
            yyjson_mut_obj_add_val(p->doc, v, "name", yyjson_mut_obj_get(target, "name"));
        else
            yyjson_mut_obj_add_val(p->doc, v, "target", target);
        need(p, ';');
    } else if (word(p, "call")) {
        kind = "call";
        yyjson_mut_obj_add_val(p->doc, v, "value", selector(p, 0));
        need(p, ';');
    } else if (word(p, "after")) {
        kind = "after";
        yyjson_mut_obj_add_val(p->doc, v, "name", identifier(p));
        need(p, '(');
        yyjson_mut_obj_add_val(p->doc, v, "value", selector(p, 0));
        need(p, ')');
        yyjson_mut_obj_add_val(p->doc, v, "body", rtl_statements(p, depth + 1));
    } else if (word(p, "goto")) {
        kind = "goto";
        yyjson_mut_obj_add_val(p->doc, v, "name", identifier(p));
        need(p, ';');
    } else if (word(p, "cancel")) {
        kind = "cancel";
        yyjson_mut_obj_add_val(p->doc, v, "name", identifier(p));
        need(p, ';');
    } else if (word(p, "return")) {
        kind = "return";
        need(p, ';');
    } else {
        bool bind = word(p, "let");
        kind = bind ? "let" : "assign";
        yyjson_mut_obj_add_val(p->doc, v, "name", bind ? binding_name(p) : identifier(p));
        if (bind && take(p, ':'))
            yyjson_mut_obj_add_val(p->doc, v, "type", identifier(p));
        if (!bind && p->kind == 268) {
            char op[] = {p->token[0], 0};
            yyjson_mut_obj_add_strcpy(p->doc, v, "compound", op);
            next(p);
        } else
            need(p, '=');
        yyjson_mut_obj_add_val(p->doc, v, "value", selector(p, 0));
        need(p, ';');
    }
    yyjson_mut_obj_add_str(p->doc, v, "kind", kind);
    return v;
}
static yyjson_mut_val *rtl_statements(parser_t *p, unsigned depth)
{
    yyjson_mut_val *body = yyjson_mut_arr(p->doc);
    if (!need(p, '{'))
        return body;
    while (!p->failed && p->kind != '}')
        yyjson_mut_arr_append(body, rtl_statement(p, depth));
    need(p, '}');
    return body;
}
static yyjson_mut_val *overlay_items(parser_t *p, unsigned depth)
{
    if (depth > 32) {
        syntax_error(p, "E_FLOW_CAPABILITY: nested structural region");
        return NULL;
    }
    yyjson_mut_val *items = yyjson_mut_arr(p->doc);
    if (!need(p, '{'))
        return items;
    while (!p->failed && p->kind != '}') {
        yyjson_mut_val *item = yyjson_mut_obj(p->doc);
        const char *kind = NULL;
        if (word(p, "fsm")) {
            kind = "fsm";
            yyjson_mut_obj_add_val(p->doc, item, "name", identifier(p));
            need(p, '(');
            need_word(p, "initial");
            need(p, ':');
            yyjson_mut_obj_add_val(p->doc, item, "initial", identifier(p));
            need(p, ')');
            yyjson_mut_obj_add_val(p->doc, item, "items", overlay_items(p, depth + 1));
        } else if (word(p, "state")) {
            kind = "state";
            yyjson_mut_obj_add_val(p->doc, item, "name", identifier(p));
            yyjson_mut_obj_add_val(p->doc, item, "items", overlay_items(p, depth + 1));
        } else if (p->kind == 256 && (!strcmp(p->text, "enter") || !strcmp(p->text, "exit"))) {
            kind = word(p, "enter") ? "enter" : "exit";
            if (!strcmp(kind, "exit"))
                next(p);
            yyjson_mut_obj_add_val(p->doc, item, "body", rtl_statements(p, 0));
        } else if (word(p, "extern")) {
            kind = extern_declaration(p, item);
            if (!strcmp(kind, "extern_array"))
                extern_array(p, item);
        } else if (word(p, "replace")) {
            kind = "replace";
            yyjson_mut_obj_add_val(p->doc, item, "old", identifier(p));
            need_word(p, "with");
            yyjson_mut_obj_add_val(p->doc, item, "name", identifier(p));
            yyjson_mut_obj_add_val(p->doc, item, "body", rtl_statements(p, 0));
        } else if (word(p, "reg")) {
            kind = "reg";
            yyjson_mut_obj_add_val(p->doc, item, "name", identifier(p));
            need(p, ':');
            yyjson_mut_obj_add_val(p->doc, item, "type", identifier(p));
            if (take(p, '='))
                yyjson_mut_obj_add_val(p->doc, item, "value", selector(p, 0));
            need(p, ';');
        } else if (word(p, "lifecycle")) {
            kind = "lifecycle";
            need(p, '{');
            need_word(p, "start");
            need(p, ':');
            yyjson_mut_obj_add_val(p->doc, item, "start", identifier(p));
            need(p, ';');
            need_word(p, "stop");
            need(p, ':');
            yyjson_mut_obj_add_val(p->doc, item, "stop", identifier(p));
            need(p, ';');
            need(p, '}');
        } else if (word(p, "on")) {
            kind = "on";
            yyjson_mut_obj_add_val(p->doc, item, "name", identifier(p));
            need(p, '(');
            yyjson_mut_obj_add_val(p->doc, item, "event", selector(p, 0));
            need(p, ')');
            yyjson_mut_obj_add_val(p->doc, item, "body", rtl_statements(p, 0));
        } else if (word(p, "const")) {
            kind = "const";
            yyjson_mut_obj_add_val(p->doc, item, "name", identifier(p));
            if (take(p, ':')) {
                if (p->kind != 256)
                    syntax_error(p, "Expected constant type");
                else {
                    yyjson_mut_obj_add_strcpy(p->doc, item, "type", p->text);
                    next(p);
                }
            }
            need(p, '=');
            yyjson_mut_obj_add_val(p->doc, item, "value", selector(p, 0));
            need(p, ';');
        } else if (word(p, "generate")) {
            kind = "generate";
            yyjson_mut_obj_add_val(p->doc, item, "name", identifier(p));
            need_word(p, "for");
            yyjson_mut_obj_add_val(p->doc, item, "variable", identifier(p));
            need_word(p, "in");
            yyjson_mut_obj_add_val(p->doc, item, "start", selector(p, 0));
            bool inclusive = p->kind == 261;
            if (!take(p, 260) && !take(p, 261))
                syntax_error(p, "Generate requires a range");
            yyjson_mut_obj_add_bool(p->doc, item, "inclusive", inclusive);
            yyjson_mut_obj_add_val(p->doc, item, "end", selector(p, 0));
            if (word(p, "step"))
                yyjson_mut_obj_add_val(p->doc, item, "step", selector(p, 0));
            yyjson_mut_obj_add_val(p->doc, item, "items", overlay_items(p, depth + 1));
        } else if (word(p, "ref")) {
            kind = "ref";
            if (p->kind != 256) {
                syntax_error(p, "Expected ref kind");
                break;
            }
            yyjson_mut_obj_add_strcpy(p->doc, item, "type", p->text);
            next(p);
            if (take(p, '<')) {
                type_name(p, item);
                need(p, '>');
            }
            yyjson_mut_obj_add_val(p->doc, item, "name", structural_name(p));
            need(p, '=');
            yyjson_mut_obj_add_val(p->doc, item, "value", selector(p, 0));
            need(p, ';');
        } else if (word(p, "delete")) {
            if (word(p, "region")) {
                kind = "delete_region";
                if (p->kind != 257)
                    syntax_error(p, "Region deletion requires a literal name");
                yyjson_mut_val *name = value(p, 0);
                const char *s = yyjson_mut_get_str(name);
                if (!s || !s[0] || memchr(s, 0, yyjson_mut_get_len(name)))
                    syntax_error(p, "Invalid region name");
                yyjson_mut_obj_add_val(p->doc, item, "name", name);
            } else {
                kind = "delete";
                yyjson_mut_obj_add_val(p->doc, item, "name", structural_name(p));
            }
            need(p, ';');
        } else if (word(p, "connect")) {
            kind = "connect";
            yyjson_mut_obj_add_val(p->doc, item, "from", selector(p, 0));
            need(p, '-');
            need(p, '>');
            yyjson_mut_obj_add_val(p->doc, item, "to", selector(p, 0));
            need(p, ';');
        } else if (word(p, "graph")) {
            kind = "graph";
            yyjson_mut_obj_add_val(p->doc, item, "name", structural_name(p));
            yyjson_mut_obj_add_val(p->doc, item, "items", overlay_items(p, depth + 1));
        } else if (word(p, "node")) {
            kind = "node";
            yyjson_mut_obj_add_val(p->doc, item, "name", structural_name(p));
            need(p, ':');
            type_name(p, item);
            if (p->kind == '(')
                type_arguments(p, item);
            if (!take(p, ';'))
                yyjson_mut_obj_add_val(p->doc, item, "items", overlay_items(p, depth + 1));
        } else if (word(p, "in"))
            kind = "in";
        else if (word(p, "out"))
            kind = "out";
        else if (word(p, "local"))
            kind = "local";
        else if (word(p, "setting"))
            kind = "setting";
        else if (word(p, "target"))
            kind = "target";
        else {
            syntax_error(p, "E_FLOW_CAPABILITY: unsupported overlay statement");
            break;
        }
        if (!strcmp(kind, "in") || !strcmp(kind, "out") || !strcmp(kind, "local") ||
            !strcmp(kind, "setting") || !strcmp(kind, "target")) {
            yyjson_mut_val *label = p->kind == 257 ? string_value(p) : structural_name(p);
            if (yyjson_mut_is_str(label) &&
                memchr(yyjson_mut_get_str(label), 0, yyjson_mut_get_len(label)))
                syntax_error(p, "Invalid parameter label");
            yyjson_mut_obj_add_val(p->doc, item, "name", label);
            need(p, ':');
            if (!word(p, "pulse")) {
                yyjson_mut_obj_add_val(p->doc, item, "type", structural_name(p));
                if (take(p, '='))
                    yyjson_mut_obj_add_val(p->doc, item, "value", selector(p, 0));
            } else if (!strcmp(kind, "local") || !strcmp(kind, "setting") ||
                       !strcmp(kind, "target"))
                syntax_error(p, "Storage requires a data type");
            need(p, ';');
        }
        yyjson_mut_obj_add_str(p->doc, item, "kind", kind);
        yyjson_mut_arr_append(items, item);
    }
    need(p, '}');
    return items;
}
yyjson_mut_doc *flow_core_parse(const char *source, size_t size, nemoflow_diagnostic_t *report)
{
    if (!source || memchr(source, 0, size)) {
        flow_core_error(report, NEMOFLOW_INVALID_ARGUMENT, "E_FLOW_SYNTAX: embedded NUL");
        return NULL;
    }
    yyjson_mut_doc *d = yyjson_mut_doc_new(NULL);
    if (!d) {
        flow_core_error(report, NEMOFLOW_OUT_OF_MEMORY, "E_FLOW_SYNTAX: allocation failed");
        return NULL;
    }
    parser_t p = {.begin = source,
                  .p = source,
                  .end = source + size,
                  .token = source,
                  .doc = d,
                  .report = report};
    yyjson_mut_val *roots = yyjson_mut_arr(d);
    yyjson_mut_doc_set_root(d, roots);
    next(&p);
    while (!p.failed && p.kind) {
        yyjson_mut_val *root = yyjson_mut_obj(d), *attrs = yyjson_mut_obj(d);
        bool annotated = take(&p, '@');
        if (annotated && !need(&p, '['))
            break;
        while (annotated && !p.failed) {
            yyjson_mut_val *key = identifier(&p);
            const char *name = yyjson_mut_get_str(key);
            if (!name || (strcmp(name, "file_id") && strcmp(name, "base_sha256")) ||
                yyjson_mut_obj_get(attrs, name)) {
                syntax_error(&p, "Unknown/duplicate root attribute");
                break;
            }
            if (!need(&p, '='))
                break;
            yyjson_mut_val *v = value(&p, 0);
            if (!v || !yyjson_mut_obj_add(attrs, key, v)) {
                syntax_error(&p, "Invalid attribute");
                break;
            }
            if (!take(&p, ','))
                break;
        }
        if (annotated && !need(&p, ']'))
            break;
        if (word(&p, "extern")) {
            if (annotated)
                syntax_error(&p, "Extern declarations cannot have root attributes");
            const char *kind = extern_declaration(&p, root);
            if (!strcmp(kind, "extern_array"))
                extern_array(&p, root);
            yyjson_mut_obj_add_str(d, root, "kind", kind);
            yyjson_mut_arr_append(roots, root);
            continue;
        }
        if (word(&p, "import")) {
            if (annotated || p.kind != 257) {
                syntax_error(&p, "Expected import \"path\" as Namespace;");
                break;
            }
            yyjson_mut_obj_add_str(d, root, "kind", "import");
            yyjson_mut_obj_add_val(d, root, "path", string_value(&p));
            need_word(&p, "as");
            yyjson_mut_obj_add_val(d, root, "name", identifier(&p));
            need(&p, ';');
            yyjson_mut_arr_append(roots, root);
            continue;
        }
        if (word(&p, "module")) {
            yyjson_mut_obj_add_str(d, root, "kind", "module");
            yyjson_mut_obj_add_val(d, root, "attrs", attrs);
            yyjson_mut_obj_add_val(d, root, "name", identifier(&p));
            need(&p, '(');
            yyjson_mut_val *params = yyjson_mut_arr(d);
            while (!p.failed && p.kind != ')') {
                yyjson_mut_val *param = yyjson_mut_obj(d);
                yyjson_mut_obj_add_val(d, param, "name", identifier(&p));
                need(&p, ':');
                if (p.kind != 256)
                    syntax_error(&p, "Expected template parameter type");
                else {
                    yyjson_mut_obj_add_strcpy(d, param, "type", p.text);
                    next(&p);
                }
                if (take(&p, '='))
                    yyjson_mut_obj_add_val(d, param, "default", selector(&p, 0));
                yyjson_mut_arr_append(params, param);
                if (!take(&p, ','))
                    break;
            }
            need(&p, ')');
            yyjson_mut_obj_add_val(d, root, "params", params);
            yyjson_mut_obj_add_val(d, root, "items", overlay_items(&p, 0));
            yyjson_mut_arr_append(roots, root);
            continue;
        }
        if (word(&p, "const")) {
            yyjson_mut_obj_add_str(d, root, "kind", "const");
            yyjson_mut_obj_add_val(d, root, "attrs", attrs);
            yyjson_mut_obj_add_val(d, root, "name", identifier(&p));
            if (take(&p, ':')) {
                if (p.kind != 256)
                    syntax_error(&p, "Expected constant type");
                else {
                    yyjson_mut_obj_add_strcpy(d, root, "type", p.text);
                    next(&p);
                }
            }
            need(&p, '=');
            yyjson_mut_obj_add_val(d, root, "value", selector(&p, 0));
            need(&p, ';');
            yyjson_mut_arr_append(roots, root);
            continue;
        }
        if (word(&p, "overlay")) {
            yyjson_mut_val *name = identifier(&p);
            if (!name || !need_word(&p, "on"))
                break;
            yyjson_mut_obj_add_str(d, root, "kind", "overlay");
            yyjson_mut_obj_add_val(d, root, "attrs", attrs);
            yyjson_mut_obj_add_val(d, root, "name", name);
            yyjson_mut_obj_add_val(d, root, "selector", selector(&p, 0));
            yyjson_mut_obj_add_val(d, root, "items", overlay_items(&p, 0));
            yyjson_mut_arr_append(roots, root);
            continue;
        }
        if (!need_word(&p, "complete") || !need_word(&p, "script"))
            break;
        yyjson_mut_val *anchor = yyjson_mut_obj_get(attrs, "file_id"),
                       *hash = yyjson_mut_obj_get(attrs, "base_sha256");
        bool anchored = anchor || hash;
        if (anchored) {
            if (!yyjson_mut_is_uint(anchor) || !yyjson_mut_get_uint(anchor) ||
                !yyjson_mut_is_str(hash) || yyjson_mut_get_len(hash) != 64) {
                syntax_error(&p, "Root requires a positive file_id and a 64-digit base_sha256");
                break;
            }
            const char *hash_text = yyjson_mut_get_str(hash);
            for (size_t i = 0; i < 64; i++)
                if (!isxdigit((unsigned char)hash_text[i]))
                    syntax_error(&p, "Invalid base_sha256");
        }
        if (p.failed)
            break;
        yyjson_mut_val *name = identifier(&p);
        if (!name || !need_word(&p, "on"))
            break;
        yyjson_mut_val *owner = NULL;
        if (word(&p, "none"))
            owner = yyjson_mut_uint(d, 0);
        else {
            if (!need_word(&p, "object") || !need(&p, '(') || !need_word(&p, "file_id") ||
                !need(&p, '('))
                break;
            owner = integer(&p);
            if (!need(&p, ')') || !need(&p, ')'))
                break;
            if (!anchored && !yyjson_mut_get_uint(owner)) {
                syntax_error(&p, "Owner selection requires a positive file ID");
                break;
            }
        }
        if (!yyjson_mut_is_uint(owner)) {
            syntax_error(&p, "Invalid owner file ID");
            break;
        }
        if (!anchored) {
            yyjson_mut_obj_add_str(d, root, "kind", "complete");
            yyjson_mut_obj_add_val(d, root, "attrs", attrs);
            yyjson_mut_obj_add_val(d, root, "name", name);
            yyjson_mut_obj_add_val(d, root, "owner", owner);
            if (take(&p, '=')) {
                type_name(&p, root);
                type_arguments(&p, root);
                need(&p, ';');
            } else
                yyjson_mut_obj_add_val(d, root, "items", overlay_items(&p, 0));
            yyjson_mut_arr_append(roots, root);
            continue;
        }
        yyjson_mut_val *records = yyjson_mut_arr(d);
        if (!need(&p, '{'))
            break;
        while (!p.failed && p.kind != '}') {
            if (!need_word(&p, "raw"))
                break;
            if (p.kind != 256) {
                syntax_error(&p, "Expected raw object kind");
                break;
            }
            yyjson_mut_val *kind = yyjson_mut_strcpy(d, p.text), *symbol = NULL;
            next(&p);
            const char *k = yyjson_mut_get_str(kind);
            if (!k || (strcmp(k, "self") && strcmp(k, "behavior") && strcmp(k, "io") &&
                       strcmp(k, "parameter") && strcmp(k, "operation") && strcmp(k, "link"))) {
                syntax_error(&p, "Unknown raw object kind");
                break;
            }
            symbol = strcmp(k, "self") ? identifier(&p) : yyjson_mut_str(d, "self");
            if (!symbol || !need(&p, '='))
                break;
            size_t previous_index, previous_count;
            yyjson_mut_val *previous;
            yyjson_mut_arr_foreach(records, previous_index, previous_count, previous)
            {
                if (yyjson_mut_equals(symbol, yyjson_mut_obj_get(previous, "symbol")))
                    syntax_error(&p, "Duplicate raw declaration");
            }
            if (p.kind != '{') {
                syntax_error(&p, "Raw declaration requires a record literal");
                break;
            }
            yyjson_mut_val *record = value(&p, 0), *decl = yyjson_mut_obj(d);
            if (!record || !yyjson_mut_is_obj(record) || !need(&p, ';')) {
                syntax_error(&p, "Expected raw record");
                break;
            }
            if (!yyjson_mut_obj_add_val(d, decl, "kind", kind) ||
                !yyjson_mut_obj_add_val(d, decl, "symbol", symbol) ||
                !yyjson_mut_obj_add_val(d, decl, "data", record) ||
                !yyjson_mut_arr_append(records, decl)) {
                syntax_error(&p, "Out of memory");
                break;
            }
        }
        if (!need(&p, '}'))
            break;
        if (!yyjson_mut_obj_add_val(d, root, "attrs", attrs) ||
            !yyjson_mut_obj_add_val(d, root, "name", name) ||
            !yyjson_mut_obj_add_val(d, root, "owner", owner) ||
            !yyjson_mut_obj_add_val(d, root, "records", records) ||
            !yyjson_mut_arr_append(roots, root))
            syntax_error(&p, "Out of memory");
    }
    free(p.text);
    if (!p.failed && yyjson_mut_arr_size(roots) == 0)
        syntax_error(&p, "Expected at least one complete script");
    if (p.failed) {
        yyjson_mut_doc_free(d);
        return NULL;
    }
    return d;
}
static void print_value(flow_buffer_t *b, yyjson_mut_val *v, unsigned depth)
{
    yyjson_mut_val *bytes = yyjson_mut_obj_get(v, "$bytes"), *guid = yyjson_mut_obj_get(v, "$guid");
    if (bytes || guid) {
        flow_printf(b, "%s\"%s\"", bytes ? "bytes" : "guid",
                    yyjson_mut_get_str(bytes ? bytes : guid));
        return;
    }
    if (yyjson_mut_is_obj(v)) {
        flow_append(b, "{", 1);
        size_t i, n;
        yyjson_mut_val *key, *item;
        yyjson_mut_obj_foreach(v, i, n, key, item)
        {
            flow_printf(b, "\n%*s", (int)(depth * 4), "");
            size_t key_size = 0;
            char *key_text = yyjson_mut_val_write(key, 0, &key_size);
            if (!key_text)
                b->failed = true;
            else
                flow_append(b, key_text, key_size);
            free(key_text);
            flow_append(b, ": ", 2);
            print_value(b, item, depth + 1);
            flow_append(b, ",", 1);
        }
        flow_printf(b, "\n%*s}", (int)((depth - 1) * 4), "");
    } else if (yyjson_mut_is_arr(v)) {
        flow_append(b, "[", 1);
        size_t i, n;
        yyjson_mut_val *item;
        yyjson_mut_arr_foreach(v, i, n, item)
        {
            if (i)
                flow_append(b, ", ", 2);
            print_value(b, item, depth + 1);
        }
        flow_append(b, "]", 1);
    } else if (yyjson_mut_is_null(v))
        flow_append(b, "none", 4);
    else {
        size_t size = 0;
        char *s = yyjson_mut_val_write(v, 0, &size);
        if (!s)
            b->failed = true;
        else
            flow_append(b, s, size);
        free(s);
    }
}
static void print_selector(flow_buffer_t *b, yyjson_mut_val *v);
static void print_name(flow_buffer_t *b, yyjson_mut_val *v)
{
    const char *s = yyjson_mut_get_str(v);
    bool simple = s && (isalpha((unsigned char)*s) || *s == '_');
    for (const char *p = s; p && *p; ++p)
        if (!isalnum((unsigned char)*p) && *p != '_')
            simple = false;
    if (simple && reserved_name(s))
        simple = false;
    if (simple)
        flow_printf(b, "%s", s);
    else
        print_value(b, v, 1);
}
static void print_arguments(flow_buffer_t *b, yyjson_mut_val *args)
{
    flow_append(b, "(", 1);
    size_t i, n;
    yyjson_mut_val *v;
    yyjson_mut_arr_foreach(args, i, n, v)
    {
        if (i)
            flow_append(b, ", ", 2);
        yyjson_mut_val *argument = v, *key = yyjson_mut_obj_get(v, "key");
        if (key) {
            print_selector(b, key);
            flow_append(b, ": ", 2);
            argument = yyjson_mut_obj_get(v, "value");
        }
        print_selector(b, argument);
    }
    flow_append(b, ")", 1);
}
static void print_selector(flow_buffer_t *b, yyjson_mut_val *v)
{
    yyjson_mut_val *duration = yyjson_mut_obj_get(v, "$time");
    if (yyjson_mut_obj_size(v) == 1 && yyjson_mut_is_real(duration)) {
        flow_printf(b, "%.17gms", yyjson_mut_get_real(duration));
        return;
    }
    const char *expr = yyjson_mut_get_str(yyjson_mut_obj_get(v, "expr"));
    if (expr) {
        flow_append(b, "(", 1);
        if (!strcmp(expr, "binary")) {
            print_selector(b, yyjson_mut_obj_get(v, "left"));
            flow_printf(b, " %s ", yyjson_mut_get_str(yyjson_mut_obj_get(v, "op")));
            print_selector(b, yyjson_mut_obj_get(v, "right"));
        } else if (!strcmp(expr, "unary")) {
            flow_printf(b, "%s", yyjson_mut_get_str(yyjson_mut_obj_get(v, "op")));
            print_selector(b, yyjson_mut_obj_get(v, "value"));
        } else {
            print_selector(b, yyjson_mut_obj_get(v, "condition"));
            flow_append(b, " ? ", 3);
            print_selector(b, yyjson_mut_obj_get(v, "then"));
            flow_append(b, " : ", 3);
            print_selector(b, yyjson_mut_obj_get(v, "else"));
        }
        flow_append(b, ")", 1);
        return;
    }
    if (yyjson_mut_is_arr(v)) {
        flow_append(b, "[", 1);
        size_t i, n;
        yyjson_mut_val *a;
        yyjson_mut_arr_foreach(v, i, n, a)
        {
            if (i)
                flow_append(b, ", ", 2);
            print_selector(b, a);
        }
        flow_append(b, "]", 1);
        return;
    }
    yyjson_mut_val *name = yyjson_mut_obj_get(v, "name");
    if (!name) {
        print_value(b, v, 1);
        return;
    }
    if (yyjson_mut_obj_get(v, "args"))
        flow_printf(b, "%s", yyjson_mut_get_str(name));
    else
        print_name(b, name);
    if (yyjson_mut_obj_get(v, "args"))
        print_arguments(b, yyjson_mut_obj_get(v, "args"));
    size_t i, n;
    yyjson_mut_val *a;
    yyjson_mut_arr_foreach(yyjson_mut_obj_get(v, "access"), i, n, a)
    {
        if (yyjson_mut_obj_get(a, "member")) {
            flow_append(b, ".", 1);
            print_name(b, yyjson_mut_obj_get(a, "member"));
        } else {
            flow_append(b, "[", 1);
            print_selector(b, yyjson_mut_obj_get(a, "index"));
            flow_append(b, "]", 1);
        }
    }
    if (yyjson_mut_obj_get(v, "port")) {
        flow_printf(b, ".%s[", yyjson_mut_get_str(yyjson_mut_obj_get(v, "port")));
        print_selector(b, yyjson_mut_obj_get(v, "index"));
        flow_append(b, "]", 1);
    }
}
static void print_type(flow_buffer_t *b, yyjson_mut_val *v)
{
    const char *qualifier = yyjson_mut_get_str(yyjson_mut_obj_get(v, "qualifier"));
    const char *name = yyjson_mut_get_str(yyjson_mut_obj_get(v, "prototype"));
    if (qualifier)
        flow_printf(b, "%s.", qualifier);
    bool simple = name && (isalpha((unsigned char)*name) || *name == '_');
    for (const char *p = name; p && *p; ++p)
        if (!isalnum((unsigned char)*p) && *p != '_')
            simple = false;
    /* Quoting every leaf is valid and avoids turning a catalog name into a keyword. */
    if (simple)
        flow_printf(b, "%s", name);
    else
        print_value(b, yyjson_mut_obj_get(v, "prototype"), 1);
}
static void print_rtl_body(flow_buffer_t *b, yyjson_mut_val *body, unsigned depth)
{
    flow_append(b, " {\n", 3);
    size_t i, n;
    yyjson_mut_val *v;
    yyjson_mut_arr_foreach(body, i, n, v)
    {
        const char *kind = yyjson_mut_get_str(yyjson_mut_obj_get(v, "kind"));
        const char *name = yyjson_mut_get_str(yyjson_mut_obj_get(v, "name"));
        yyjson_mut_val *value = yyjson_mut_obj_get(v, "value");
        flow_printf(b, "%*s", (int)(depth * 4), "");
        if (!strcmp(kind, "after")) {
            flow_printf(b, "after %s(", name);
            print_selector(b, value);
            flow_append(b, ")", 1);
            print_rtl_body(b, yyjson_mut_obj_get(v, "body"), depth + 1);
            flow_append(b, "\n", 1);
            continue;
        }
        if (!strcmp(kind, "for")) {
            flow_printf(b, "for %s in ", name);
            print_selector(b, yyjson_mut_obj_get(v, "start"));
            flow_printf(b, " %s ",
                        yyjson_mut_get_bool(yyjson_mut_obj_get(v, "inclusive")) ? "..=" : "..");
            print_selector(b, yyjson_mut_obj_get(v, "end"));
            yyjson_mut_val *step = yyjson_mut_obj_get(v, "step");
            if (step) {
                flow_append(b, " step ", 6);
                print_selector(b, step);
            }
            print_rtl_body(b, yyjson_mut_obj_get(v, "body"), depth + 1);
            flow_append(b, "\n", 1);
            continue;
        }
        if (!strcmp(kind, "case")) {
            flow_append(b, "case (", 6);
            print_selector(b, value);
            flow_append(b, ") {\n", 4);
            size_t j, m;
            yyjson_mut_val *arm;
            yyjson_mut_arr_foreach(yyjson_mut_obj_get(v, "arms"), j, m, arm)
            {
                flow_printf(b, "%*s", (int)((depth + 1) * 4), "");
                size_t k, count;
                yyjson_mut_val *label;
                yyjson_mut_arr_foreach(yyjson_mut_obj_get(arm, "labels"), k, count, label)
                {
                    if (k)
                        flow_append(b, ", ", 2);
                    print_selector(b, label);
                }
                flow_append(b, ":", 1);
                print_rtl_body(b, yyjson_mut_obj_get(arm, "body"), depth + 2);
                flow_append(b, "\n", 1);
            }
            yyjson_mut_val *fallback = yyjson_mut_obj_get(v, "else");
            if (fallback) {
                flow_printf(b, "%*sdefault:", (int)((depth + 1) * 4), "");
                print_rtl_body(b, fallback, depth + 2);
                flow_append(b, "\n", 1);
            }
            flow_printf(b, "%*s}\n", (int)(depth * 4), "");
            continue;
        }
        if (!strcmp(kind, "if") || !strcmp(kind, "if_let") || !strcmp(kind, "update")) {
            if (!strcmp(kind, "if_let")) {
                flow_printf(b, "if let %s(%s) = ",
                            yyjson_mut_get_str(yyjson_mut_obj_get(v, "pattern")), name);
                print_selector(b, value);
            } else
                flow_printf(b, "%s", kind);
            if (value && strcmp(kind, "if_let")) {
                flow_append(b, " (", 2);
                print_selector(b, value);
                flow_append(b, ")", 1);
            }
            print_rtl_body(b, yyjson_mut_obj_get(v, "body"), depth + 1);
            yyjson_mut_val *alternative = yyjson_mut_obj_get(v, "else");
            if (alternative) {
                flow_append(b, " else", 5);
                print_rtl_body(b, alternative, depth + 1);
            }
            flow_append(b, "\n", 1);
            continue;
        }
        if (!strcmp(kind, "cancel") || !strcmp(kind, "goto"))
            flow_printf(b, "%s %s", kind, name);
        else if (!strcmp(kind, "return"))
            flow_append(b, "return", 6);
        else if (!strcmp(kind, "emit")) {
            if (name)
                flow_printf(b, "emit %s", name);
            else {
                flow_append(b, "emit ", 5);
                print_selector(b, yyjson_mut_obj_get(v, "target"));
            }
        } else if (!strcmp(kind, "call")) {
            flow_append(b, "call ", 5);
            print_selector(b, value);
        } else {
            flow_printf(b, "%s%s", !strcmp(kind, "let") ? "let " : "", name);
            const char *type = yyjson_mut_get_str(yyjson_mut_obj_get(v, "type"));
            if (type)
                flow_printf(b, ": %s", type);
            const char *op = yyjson_mut_get_str(yyjson_mut_obj_get(v, "compound"));
            flow_printf(b, " %s= ", op ? op : "");
            print_selector(b, value);
        }
        flow_append(b, ";\n", 2);
    }
    flow_printf(b, "%*s}", (int)((depth - 1) * 4), "");
}
static void print_extern_object(flow_buffer_t *b, yyjson_mut_val *v, unsigned depth)
{
    flow_printf(b, "%*sextern object ", (int)(depth * 4), "");
    print_name(b, yyjson_mut_obj_get(v, "name"));
    flow_printf(b, ": %s = ", yyjson_mut_get_str(yyjson_mut_obj_get(v, "type")));
    print_selector(b, yyjson_mut_obj_get(v, "value"));
    flow_printf(b, ";\n");
}
static void print_extern_array(flow_buffer_t *b, yyjson_mut_val *v, unsigned depth)
{
    flow_printf(b, "%*sextern array ", (int)(depth * 4), "");
    print_name(b, yyjson_mut_obj_get(v, "name"));
    flow_append(b, " {\n", 3);
    size_t i, n;
    yyjson_mut_val *column;
    yyjson_mut_arr_foreach(yyjson_mut_obj_get(v, "columns"), i, n, column)
    {
        flow_printf(b, "%*scolumn ", (int)((depth + 1) * 4), "");
        print_name(b, yyjson_mut_obj_get(column, "name"));
        flow_printf(b, ": %s;\n", yyjson_mut_get_str(yyjson_mut_obj_get(column, "type")));
    }
    flow_printf(b, "%*s}\n", (int)(depth * 4), "");
}
static void print_items(flow_buffer_t *b, yyjson_mut_val *items, unsigned depth)
{
    flow_append(b, " {\n", 3);
    size_t i, n;
    yyjson_mut_val *v;
    yyjson_mut_arr_foreach(items, i, n, v)
    {
        const char *k = yyjson_mut_get_str(yyjson_mut_obj_get(v, "kind"));
        const char *name = yyjson_mut_get_str(yyjson_mut_obj_get(v, "name"));
        const char *proto = yyjson_mut_get_str(yyjson_mut_obj_get(v, "prototype"));
        if (!strcmp(k, "extern_object")) {
            print_extern_object(b, v, depth);
            continue;
        }
        if (!strcmp(k, "extern_array")) {
            print_extern_array(b, v, depth);
            continue;
        }
        flow_printf(b, "%*s%s ", (int)(depth * 4), "",
                    !strcmp(k, "delete_region") ? "delete region" : k);
        if (!strcmp(k, "replace")) {
            flow_printf(b, "%s with %s", yyjson_mut_get_str(yyjson_mut_obj_get(v, "old")), name);
            print_rtl_body(b, yyjson_mut_obj_get(v, "body"), depth + 1);
            flow_append(b, "\n", 1);
            continue;
        }
        if (!strcmp(k, "fsm") || !strcmp(k, "state")) {
            flow_printf(b, "%s", name);
            if (!strcmp(k, "fsm"))
                flow_printf(b, "(initial: %s)",
                            yyjson_mut_get_str(yyjson_mut_obj_get(v, "initial")));
            print_items(b, yyjson_mut_obj_get(v, "items"), depth + 1);
            continue;
        }
        if (!strcmp(k, "enter") || !strcmp(k, "exit")) {
            print_rtl_body(b, yyjson_mut_obj_get(v, "body"), depth + 1);
            flow_append(b, "\n", 1);
            continue;
        }
        if (!strcmp(k, "on")) {
            flow_printf(b, "%s(", name);
            print_selector(b, yyjson_mut_obj_get(v, "event"));
            flow_append(b, ")", 1);
            print_rtl_body(b, yyjson_mut_obj_get(v, "body"), depth + 1);
            flow_append(b, "\n", 1);
            continue;
        }
        if (!strcmp(k, "lifecycle")) {
            flow_printf(b, "{ start: %s; stop: %s; }\n",
                        yyjson_mut_get_str(yyjson_mut_obj_get(v, "start")),
                        yyjson_mut_get_str(yyjson_mut_obj_get(v, "stop")));
            continue;
        }
        if (!strcmp(k, "const") || !strcmp(k, "reg")) {
            print_name(b, yyjson_mut_obj_get(v, "name"));
            const char *type = yyjson_mut_get_str(yyjson_mut_obj_get(v, "type"));
            if (type)
                flow_printf(b, ": %s", type);
            if (yyjson_mut_obj_get(v, "value")) {
                flow_append(b, " = ", 3);
                print_selector(b, yyjson_mut_obj_get(v, "value"));
            }
            flow_append(b, ";\n", 2);
            continue;
        }
        if (!strcmp(k, "generate")) {
            flow_printf(b, "%s for %s in ", name,
                        yyjson_mut_get_str(yyjson_mut_obj_get(v, "variable")));
            print_selector(b, yyjson_mut_obj_get(v, "start"));
            flow_printf(b, " %s ",
                        yyjson_mut_get_bool(yyjson_mut_obj_get(v, "inclusive")) ? "..=" : "..");
            print_selector(b, yyjson_mut_obj_get(v, "end"));
            if (yyjson_mut_obj_get(v, "step")) {
                flow_append(b, " step ", 6);
                print_selector(b, yyjson_mut_obj_get(v, "step"));
            }
            print_items(b, yyjson_mut_obj_get(v, "items"), depth + 1);
            continue;
        }
        if (!strcmp(k, "ref")) {
            flow_printf(b, "%s", yyjson_mut_get_str(yyjson_mut_obj_get(v, "type")));
            if (proto) {
                flow_append(b, "<", 1);
                print_type(b, v);
                flow_append(b, ">", 1);
            }
            flow_append(b, " ", 1);
            print_name(b, yyjson_mut_obj_get(v, "name"));
            flow_append(b, " = ", 3);
            print_selector(b, yyjson_mut_obj_get(v, "value"));
        } else if (!strcmp(k, "delete_region")) {
            /* 'delete_region' is the AST tag, never source spelling. */
            print_value(b, yyjson_mut_obj_get(v, "name"), 1);
        } else if (!strcmp(k, "connect")) {
            print_selector(b, yyjson_mut_obj_get(v, "from"));
            flow_append(b, " -> ", 4);
            print_selector(b, yyjson_mut_obj_get(v, "to"));
        } else {
            print_name(b, yyjson_mut_obj_get(v, "name"));
            if (!strcmp(k, "node")) {
                flow_append(b, ": ", 2);
                print_type(b, v);
                if (yyjson_mut_obj_get(v, "arguments"))
                    print_arguments(b, yyjson_mut_obj_get(v, "arguments"));
            }
        }
        if (!strcmp(k, "in") || !strcmp(k, "out") || !strcmp(k, "local") || !strcmp(k, "setting") ||
            !strcmp(k, "target")) {
            const char *type = yyjson_mut_get_str(yyjson_mut_obj_get(v, "type"));
            flow_append(b, ": ", 2);
            if (type)
                print_name(b, yyjson_mut_obj_get(v, "type"));
            else
                flow_append(b, "pulse", 5);
            if (yyjson_mut_obj_get(v, "value")) {
                flow_append(b, " = ", 3);
                print_selector(b, yyjson_mut_obj_get(v, "value"));
            }
        }
        yyjson_mut_val *children = yyjson_mut_obj_get(v, "items");
        if (children)
            print_items(b, children, depth + 1);
        else
            flow_append(b, ";\n", 2);
    }
    flow_printf(b, "%*s}\n", (int)((depth - 1) * 4), "");
}
nemoflow_status_t flow_core_print(yyjson_mut_doc *d, char **out, size_t *size)
{
    flow_buffer_t b = {0};
    size_t i, n;
    yyjson_mut_val *root;
    flow_printf(&b, "// NeMoFlow schema 1; base assertions and bounded structural overlays.\n");
    yyjson_mut_arr_foreach(yyjson_mut_doc_get_root(d), i, n, root)
    {
        yyjson_mut_val *a = yyjson_mut_obj_get(root, "attrs");
        const char *root_kind = yyjson_mut_get_str(yyjson_mut_obj_get(root, "kind"));
        if (root_kind && !strcmp(root_kind, "import")) {
            flow_append(&b, "import ", 7);
            print_value(&b, yyjson_mut_obj_get(root, "path"), 0);
            flow_printf(&b, " as %s;\n", yyjson_mut_get_str(yyjson_mut_obj_get(root, "name")));
            continue;
        }
        if (root_kind && !strcmp(root_kind, "extern_object")) {
            print_extern_object(&b, root, 0);
            continue;
        }
        if (root_kind && !strcmp(root_kind, "extern_array")) {
            print_extern_array(&b, root, 0);
            continue;
        }
        if (root_kind && !strcmp(root_kind, "const")) {
            flow_printf(&b, "const %s", yyjson_mut_get_str(yyjson_mut_obj_get(root, "name")));
            const char *type = yyjson_mut_get_str(yyjson_mut_obj_get(root, "type"));
            if (type)
                flow_printf(&b, ": %s", type);
            flow_append(&b, " = ", 3);
            print_selector(&b, yyjson_mut_obj_get(root, "value"));
            flow_append(&b, ";\n", 2);
            continue;
        }
        if (root_kind && !strcmp(root_kind, "module")) {
            flow_printf(&b, "module %s(", yyjson_mut_get_str(yyjson_mut_obj_get(root, "name")));
            size_t j, count;
            yyjson_mut_val *param;
            yyjson_mut_arr_foreach(yyjson_mut_obj_get(root, "params"), j, count, param)
            {
                if (j)
                    flow_append(&b, ", ", 2);
                flow_printf(&b, "%s: %s", yyjson_mut_get_str(yyjson_mut_obj_get(param, "name")),
                            yyjson_mut_get_str(yyjson_mut_obj_get(param, "type")));
                if (yyjson_mut_obj_get(param, "default")) {
                    flow_append(&b, " = ", 3);
                    print_selector(&b, yyjson_mut_obj_get(param, "default"));
                }
            }
            flow_append(&b, ")", 1);
            print_items(&b, yyjson_mut_obj_get(root, "items"), 1);
            continue;
        }
        if (yyjson_mut_obj_get(root, "kind")) {
            if (yyjson_mut_obj_size(a)) {
                flow_append(&b, "@[", 2);
                size_t j, count;
                yyjson_mut_val *key, *v;
                yyjson_mut_obj_foreach(a, j, count, key, v)
                {
                    if (j)
                        flow_append(&b, ", ", 2);
                    flow_printf(&b, "%s = ", yyjson_mut_get_str(key));
                    print_value(&b, v, 1);
                }
                flow_append(&b, "]\n", 2);
            }
            const char *name = yyjson_mut_get_str(yyjson_mut_obj_get(root, "name"));
            if (!strcmp(root_kind, "complete")) {
                flow_printf(&b, "complete script %s on ", name);
                uint64_t owner = yyjson_mut_get_uint(yyjson_mut_obj_get(root, "owner"));
                if (owner)
                    flow_printf(&b, "object(file_id(%llu))", (unsigned long long)owner);
                else
                    flow_append(&b, "none", 4);
                if (yyjson_mut_obj_get(root, "prototype")) {
                    flow_append(&b, " = ", 3);
                    print_type(&b, root);
                    print_arguments(&b, yyjson_mut_obj_get(root, "arguments"));
                    flow_append(&b, ";\n", 2);
                    continue;
                }
            } else {
                flow_printf(&b, "overlay %s on ", name);
                print_selector(&b, yyjson_mut_obj_get(root, "selector"));
            }
            print_items(&b, yyjson_mut_obj_get(root, "items"), 1);
            continue;
        }
        flow_printf(&b, "@[file_id = %llu, base_sha256 = \"%s\"]\ncomplete script %s on ",
                    (unsigned long long)yyjson_mut_get_uint(yyjson_mut_obj_get(a, "file_id")),
                    yyjson_mut_get_str(yyjson_mut_obj_get(a, "base_sha256")),
                    yyjson_mut_get_str(yyjson_mut_obj_get(root, "name")));
        uint64_t owner = yyjson_mut_get_uint(yyjson_mut_obj_get(root, "owner"));
        if (owner)
            flow_printf(&b, "object(file_id(%llu))", (unsigned long long)owner);
        else
            flow_append(&b, "none", 4);
        flow_append(&b, " {\n", 3);
        size_t j, count;
        yyjson_mut_val *decl;
        yyjson_mut_arr_foreach(yyjson_mut_obj_get(root, "records"), j, count, decl)
        {
            const char *kind = yyjson_mut_get_str(yyjson_mut_obj_get(decl, "kind"));
            flow_printf(&b, "    raw %s", kind);
            if (strcmp(kind, "self"))
                flow_printf(&b, " %s", yyjson_mut_get_str(yyjson_mut_obj_get(decl, "symbol")));
            flow_append(&b, " = ", 3);
            print_value(&b, yyjson_mut_obj_get(decl, "data"), 2);
            flow_append(&b, ";\n", 2);
        }
        flow_append(&b, "}\n\n", 3);
    }
    if (b.failed) {
        free(b.data);
        return NEMOFLOW_OUT_OF_MEMORY;
    }
    *out = b.data;
    if (size)
        *size = b.size;
    return NEMOFLOW_OK;
}
nemoflow_status_t nemoflow_format(const char *source, size_t size, char **out, size_t *out_size,
                                  nemoflow_diagnostic_t *report)
{
    nemoflow_diagnostic_t local = {0};
    nemoflow_diagnostic_t *diagnostic = report ? report : &local;
    *diagnostic = (nemoflow_diagnostic_t){0};
    if (out_size)
        *out_size = 0;
    if (!out)
        return flow_core_error(diagnostic, NEMOFLOW_INVALID_ARGUMENT,
                               "E_FLOW_SYNTAX: expected formatted text output");
    *out = NULL;
    yyjson_mut_doc *d = flow_core_parse(source, size, diagnostic);
    if (!d)
        return diagnostic->status;
    nemoflow_status_t status = flow_core_print(d, out, out_size);
    yyjson_mut_doc_free(d);
    if (status != NEMOFLOW_OK)
        return flow_core_error(diagnostic, status, "E_FLOW_SYNTAX: formatting allocation failed");
    return NEMOFLOW_OK;
}
