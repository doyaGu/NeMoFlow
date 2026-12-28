#ifndef NMF_LANGUAGE_LEXER_H
#define NMF_LANGUAGE_LEXER_H

#include "../model/diagnostic.h"

/* Single-character punctuation is its own character code. */
typedef enum nmf_token_kind {
    NMF_TOKEN_END = 0,
    NMF_TOKEN_IDENTIFIER = 256,
    NMF_TOKEN_STRING,          /* "..." with JSON escapes, still encoded */
    NMF_TOKEN_INTEGER,         /* decimal or 0x hexadecimal */
    NMF_TOKEN_REAL,
    NMF_TOKEN_SPECIALIZE, NMF_TOKEN_SCOPE, NMF_TOKEN_FAT_ARROW,
    NMF_TOKEN_RANGE,           /* ..  */
    NMF_TOKEN_RANGE_INCLUSIVE, /* ..= */
    NMF_TOKEN_EQUAL,           /* ==  */
    NMF_TOKEN_NOT_EQUAL,       /* !=  */
    NMF_TOKEN_LESS_EQUAL,      /* <=  */
    NMF_TOKEN_GREATER_EQUAL,   /* >=  */
    NMF_TOKEN_AND,             /* &&  */
    NMF_TOKEN_OR,              /* ||  */
    NMF_TOKEN_COMPOUND_ASSIGN, /* += -= *= /= %= */
    NMF_TOKEN_TIME,            /* number immediately followed by ms or s */
    NMF_TOKEN_ANGLE,           /* number immediately followed by deg */
    NMF_TOKEN_LINE_COMMENT,
    NMF_TOKEN_BLOCK_COMMENT
} nmf_token_kind_t;

/* One token of lookahead over a borrowed source. */
typedef struct nmf_lexer {
    nmf_source_t source;
    size_t cursor;      /* First byte after the current token. */
    int kind;           /* nmf_token_kind_t or a punctuation character. */
    nmf_span_t span;   /* The current token. */
    const char *error;  /* Set once by a lexical error; kind is then END. */
    bool saw_comments, keep_comments;
} nmf_lexer_t;

void nmf_lexer_start(nmf_lexer_t *, nmf_source_t source);
void nmf_lexer_start_trivia(nmf_lexer_t *, nmf_source_t source);
void nmf_lexer_next(nmf_lexer_t *);
bool nmf_lexer_is(const nmf_lexer_t *, const char *word);

/* A place in a token stream that edits to values inside a statement do not
 * move: the statement boundaries (';', '{' and '}') before the token, and the
 * tokens after the last of them. */
typedef struct nmf_token_place {
    size_t boundaries, offset;
} nmf_token_place_t;
/* Account for the current token, before moving to the next. */
void nmf_token_place_step(nmf_token_place_t *, int kind);

/* One operator table drives both the parser and the canonical printer. */
enum { NMF_PREC_CONDITIONAL = 0, NMF_PREC_UNARY = 7, NMF_PREC_PRIMARY };
int nmf_binary_token(int token, const char **spelling);
int nmf_binary_precedence(const char *spelling);

#endif
