#include "lexer.h"

#include "../model/ascii.h"

#include <string.h>

static bool word_byte(unsigned char c)
{
    return nmf_ascii_alnum(c) || c == '_';
}

static void lexical_error(nmf_lexer_t *l, size_t at, const char *message)
{
    l->error = message;
    l->kind = NMF_TOKEN_END;
    l->span = (nmf_span_t){at, at};
}

/* Digits were consumed up to `p`. Extend over a fraction, an exponent and a
 * unit of time or angle. A fraction or exponent needs at least one digit, so "0..4" is a
 * range and "1.x" a member access. */
static size_t number_tail(nmf_lexer_t *l, size_t p)
{
    const char *s = l->source.text;
    size_t end = l->source.size;
    if (end - p >= 2 && s[p] == '.' && nmf_ascii_digit(s[p + 1])) {
        l->kind = NMF_TOKEN_REAL;
        p++;
        while (p < end && nmf_ascii_digit(s[p]))
            p++;
    }
    if (p < end && (s[p] == 'e' || s[p] == 'E')) {
        size_t q = p + 1;
        if (q < end && (s[q] == '+' || s[q] == '-'))
            q++;
        if (q < end && nmf_ascii_digit(s[q])) {
            l->kind = NMF_TOKEN_REAL;
            p = q;
            while (p < end && nmf_ascii_digit(s[p]))
                p++;
        }
    }
    size_t unit = end - p >= 2 && s[p] == 'm' && s[p + 1] == 's' ? 2 : p < end && s[p] == 's' ? 1 : 0;
    if (unit && (p + unit == end || !word_byte((unsigned char)s[p + unit]))) {
        l->kind = NMF_TOKEN_TIME;
        p += unit;
    } else if (end - p >= 3 && !memcmp(s + p, "deg", 3) &&
               (end - p == 3 || !word_byte((unsigned char)s[p + 3]))) {
        l->kind = NMF_TOKEN_ANGLE;
        p += 3;
    }
    return p;
}

void nmf_lexer_start(nmf_lexer_t *l, nmf_source_t source)
{
    *l = (nmf_lexer_t){.source = source};
    nmf_lexer_next(l);
}

void nmf_lexer_start_trivia(nmf_lexer_t *l, nmf_source_t source)
{
    *l = (nmf_lexer_t){.source = source, .keep_comments = true};
    nmf_lexer_next(l);
}

void nmf_lexer_next(nmf_lexer_t *l)
{
    const char *s = l->source.text;
    size_t end = l->source.size, p = l->cursor;
    for (;;) {
        while (p < end && nmf_ascii_space(s[p]))
            p++;
        if (end - p < 2 || s[p] != '/' || (s[p + 1] != '/' && s[p + 1] != '*'))
            break;
        size_t open = p;
        bool line = s[p + 1] == '/';
        p += 2;
        if (line) {
            while (p < end && s[p] != '\n')
                p++;
        } else {
            while (end - p >= 2 && !(s[p] == '*' && s[p + 1] == '/'))
                p++;
            if (end - p < 2) {
                l->cursor = p;
                lexical_error(l, open, "Unterminated comment");
                return;
            }
            p += 2;
        }
        l->saw_comments = true;
        if (l->keep_comments) {
            l->kind = line ? NMF_TOKEN_LINE_COMMENT : NMF_TOKEN_BLOCK_COMMENT;
            l->span = (nmf_span_t){open, p};
            l->cursor = p;
            return;
        }
    }
    size_t begin = p;
    if (p == end) {
        l->cursor = p;
        l->kind = NMF_TOKEN_END;
        l->span = (nmf_span_t){p, p};
        return;
    }
    unsigned char ch = (unsigned char)s[p++];
    if (nmf_ascii_alpha(ch) || ch == '_') {
        while (p < end && word_byte((unsigned char)s[p]))
            p++;
        l->kind = NMF_TOKEN_IDENTIFIER;
    } else if (nmf_ascii_digit(ch)) {
        l->kind = NMF_TOKEN_INTEGER;
        if (ch == '0' && p < end && s[p] == 'x') {
            p++;
            while (p < end && nmf_ascii_hex(s[p]))
                p++;
        } else {
            while (p < end && nmf_ascii_digit(s[p]))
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
        l->kind = NMF_TOKEN_STRING;
    } else {
        l->kind = ch;
        if (p < end) {
            char c = s[p];
            if (ch == ':' && c == ':') {
                ++p;
                l->kind = NMF_TOKEN_SCOPE;
                if (p < end && s[p] == '<') {
                    ++p;
                    l->kind = NMF_TOKEN_SPECIALIZE;
                }
            } else if (ch == '=' && c == '>') {
                ++p;
                l->kind = NMF_TOKEN_FAT_ARROW;
            } else if (ch == '.' && c == '.') {
                p++;
                l->kind = NMF_TOKEN_RANGE;
                if (p < end && s[p] == '=') {
                    p++;
                    l->kind = NMF_TOKEN_RANGE_INCLUSIVE;
                }
            } else if ((ch == '=' || ch == '!' || ch == '<' || ch == '>') && c == '=') {
                p++;
                l->kind = ch == '=' ? NMF_TOKEN_EQUAL
                          : ch == '!' ? NMF_TOKEN_NOT_EQUAL
                          : ch == '<' ? NMF_TOKEN_LESS_EQUAL
                                      : NMF_TOKEN_GREATER_EQUAL;
            } else if ((ch == '&' || ch == '|') && c == (char)ch) {
                p++;
                l->kind = ch == '&' ? NMF_TOKEN_AND : NMF_TOKEN_OR;
            } else if (ch && strchr("+-*/%", ch) && c == '=') {
                p++;
                l->kind = NMF_TOKEN_COMPOUND_ASSIGN;
            }
        }
    }
    l->cursor = p;
    l->span = (nmf_span_t){begin, p};
}

void nmf_token_place_step(nmf_token_place_t *place, int kind)
{
    if (kind == ';' || kind == '{' || kind == '}') {
        ++place->boundaries;
        place->offset = 0;
    } else {
        ++place->offset;
    }
}

bool nmf_lexer_is(const nmf_lexer_t *l, const char *word)
{
    size_t n = l->span.end - l->span.begin;
    return l->kind == NMF_TOKEN_IDENTIFIER && strlen(word) == n &&
           !memcmp(l->source.text + l->span.begin, word, n);
}

static const struct {
    int kind, level;
    const char *op;
} binary[] = {
    {NMF_TOKEN_OR, 1, "||"},         {NMF_TOKEN_AND, 2, "&&"},
    {NMF_TOKEN_EQUAL, 3, "=="},      {NMF_TOKEN_NOT_EQUAL, 3, "!="},
    {'<', 4, "<"},                  {'>', 4, ">"},
    {NMF_TOKEN_LESS_EQUAL, 4, "<="}, {NMF_TOKEN_GREATER_EQUAL, 4, ">="},
    {'+', 5, "+"},                  {'-', 5, "-"},
    {'*', 6, "*"},                  {'/', 6, "/"},
    {'%', 6, "%"},
};

int nmf_binary_token(int token, const char **spelling)
{
    for (size_t i = 0; i < sizeof(binary) / sizeof(*binary); i++)
        if (binary[i].kind == token) {
            *spelling = binary[i].op;
            return binary[i].level;
        }
    return -1;
}

int nmf_binary_precedence(const char *spelling)
{
    for (size_t i = 0; i < sizeof(binary) / sizeof(*binary); i++)
        if (!strcmp(binary[i].op, spelling))
            return binary[i].level;
    return -1;
}
