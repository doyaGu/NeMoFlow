#ifndef NEMOFLOW_LANGUAGE_LEXER_H
#define NEMOFLOW_LANGUAGE_LEXER_H

#include "../model/diagnostic.h"

/* Single-character punctuation is its own character code. */
typedef enum flow_token_kind {
    FLOW_TOKEN_END = 0,
    FLOW_TOKEN_IDENTIFIER = 256,
    FLOW_TOKEN_STRING,          /* "..." with JSON escapes, still encoded */
    FLOW_TOKEN_INTEGER,         /* decimal or 0x hexadecimal */
    FLOW_TOKEN_REAL,
    FLOW_TOKEN_RANGE,           /* ..  */
    FLOW_TOKEN_RANGE_INCLUSIVE, /* ..= */
    FLOW_TOKEN_EQUAL,           /* ==  */
    FLOW_TOKEN_NOT_EQUAL,       /* !=  */
    FLOW_TOKEN_LESS_EQUAL,      /* <=  */
    FLOW_TOKEN_GREATER_EQUAL,   /* >=  */
    FLOW_TOKEN_AND,             /* &&  */
    FLOW_TOKEN_OR,              /* ||  */
    FLOW_TOKEN_COMPOUND_ASSIGN, /* += -= *= /= %= */
    FLOW_TOKEN_TIME             /* number immediately followed by ms or s */
} flow_token_kind_t;

/* One token of lookahead over a borrowed source. */
typedef struct flow_lexer {
    flow_source_t source;
    size_t cursor;      /* First byte after the current token. */
    int kind;           /* flow_token_kind_t or a punctuation character. */
    flow_span_t span;   /* The current token. */
    const char *error;  /* Set once by a lexical error; kind is then END. */
} flow_lexer_t;

void flow_lexer_start(flow_lexer_t *, flow_source_t source);
void flow_lexer_next(flow_lexer_t *);
bool flow_lexer_is(const flow_lexer_t *, const char *word);

#endif
