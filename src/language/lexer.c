#include "lexer.h"

#include <ctype.h>
#include <string.h>

static bool word_byte(unsigned char c)
{
    return isalnum(c) || c == '_';
}

static void lexical_error(flow_lexer_t *l, size_t at, const char *message)
{
    l->error = message;
    l->kind = FLOW_TOKEN_END;
    l->span = (flow_span_t){at, at};
}

/* Digits were consumed up to `p`. Extend over a fraction, an exponent and a
 * time unit. A fraction or exponent needs at least one digit, so "0..4" is a
 * range and "1.x" a member access. */
static size_t number_tail(flow_lexer_t *l, size_t p)
{
    const char *s = l->source.text;
    size_t end = l->source.size;
    if (end - p >= 2 && s[p] == '.' && isdigit((unsigned char)s[p + 1])) {
        l->kind = FLOW_TOKEN_REAL;
        p++;
        while (p < end && isdigit((unsigned char)s[p]))
            p++;
    }
    if (p < end && (s[p] == 'e' || s[p] == 'E')) {
        size_t q = p + 1;
        if (q < end && (s[q] == '+' || s[q] == '-'))
            q++;
        if (q < end && isdigit((unsigned char)s[q])) {
            l->kind = FLOW_TOKEN_REAL;
            p = q;
            while (p < end && isdigit((unsigned char)s[p]))
                p++;
        }
    }
    size_t unit = end - p >= 2 && s[p] == 'm' && s[p + 1] == 's' ? 2 : p < end && s[p] == 's' ? 1 : 0;
    if (unit && (p + unit == end || !word_byte((unsigned char)s[p + unit]))) {
        l->kind = FLOW_TOKEN_TIME;
        p += unit;
    }
    return p;
}

void flow_lexer_start(flow_lexer_t *l, flow_source_t source)
{
    *l = (flow_lexer_t){.source = source};
    flow_lexer_next(l);
}

void flow_lexer_next(flow_lexer_t *l)
{
    const char *s = l->source.text;
    size_t end = l->source.size, p = l->cursor;
    for (;;) {
        while (p < end && isspace((unsigned char)s[p]))
            p++;
        if (end - p >= 2 && s[p] == '/' && s[p + 1] == '/') {
            while (p < end && s[p] != '\n')
                p++;
        } else if (end - p >= 2 && s[p] == '/' && s[p + 1] == '*') {
            size_t open = p;
            p += 2;
            while (end - p >= 2 && !(s[p] == '*' && s[p + 1] == '/'))
                p++;
            if (end - p < 2) {
                l->cursor = p;
                lexical_error(l, open, "Unterminated comment");
                return;
            }
            p += 2;
        } else
            break;
    }
    size_t begin = p;
    if (p == end) {
        l->cursor = p;
        l->kind = FLOW_TOKEN_END;
        l->span = (flow_span_t){p, p};
        return;
    }
    unsigned char ch = (unsigned char)s[p++];
    if (isalpha(ch) || ch == '_') {
        while (p < end && word_byte((unsigned char)s[p]))
            p++;
        l->kind = FLOW_TOKEN_IDENTIFIER;
    } else if (isdigit(ch)) {
        l->kind = FLOW_TOKEN_INTEGER;
        if (ch == '0' && p < end && s[p] == 'x') {
            p++;
            while (p < end && isxdigit((unsigned char)s[p]))
                p++;
        } else {
            while (p < end && isdigit((unsigned char)s[p]))
                p++;
            p = number_tail(l, p);
        }
    } else if (ch == '"') {
        bool closed = false;
        while (p < end && !closed) {
            char c = s[p++];
            if (c == '"')
                closed = true;
            else if (c == '\\' && p < end)
                p++;
        }
        if (!closed) {
            l->cursor = p;
            lexical_error(l, begin, "Unterminated string");
            return;
        }
        l->kind = FLOW_TOKEN_STRING;
    } else {
        l->kind = ch;
        if (p < end) {
            char c = s[p];
            if (ch == '.' && c == '.') {
                p++;
                l->kind = FLOW_TOKEN_RANGE;
                if (p < end && s[p] == '=') {
                    p++;
                    l->kind = FLOW_TOKEN_RANGE_INCLUSIVE;
                }
            } else if ((ch == '=' || ch == '!' || ch == '<' || ch == '>') && c == '=') {
                p++;
                l->kind = ch == '=' ? FLOW_TOKEN_EQUAL
                          : ch == '!' ? FLOW_TOKEN_NOT_EQUAL
                          : ch == '<' ? FLOW_TOKEN_LESS_EQUAL
                                      : FLOW_TOKEN_GREATER_EQUAL;
            } else if ((ch == '&' || ch == '|') && c == (char)ch) {
                p++;
                l->kind = ch == '&' ? FLOW_TOKEN_AND : FLOW_TOKEN_OR;
            } else if (ch && strchr("+-*/%", ch) && c == '=') {
                p++;
                l->kind = FLOW_TOKEN_COMPOUND_ASSIGN;
            }
        }
    }
    l->cursor = p;
    l->span = (flow_span_t){begin, p};
}

bool flow_lexer_is(const flow_lexer_t *l, const char *word)
{
    size_t n = l->span.end - l->span.begin;
    return l->kind == FLOW_TOKEN_IDENTIFIER && strlen(word) == n &&
           !memcmp(l->source.text + l->span.begin, word, n);
}
