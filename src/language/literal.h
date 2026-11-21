#ifndef NMF_LANGUAGE_LITERAL_H
#define NMF_LANGUAGE_LITERAL_H

#include "../model/arena.h"
#include "../model/common.h"

/* Scalar spellings shared by the parser and the printers. Strings use JSON
 * escapes and must be valid UTF-8; reals print in their shortest form that
 * reads back to the same binary64 value. */

/* Decode a quoted string token, quotes included. False on a bad escape or
 * encoding, or when the arena is exhausted. */
bool nmf_literal_decode_string(nmf_arena_t *, const char *token, size_t size, nmf_text_t *out);
void nmf_literal_write_string(nmf_buffer_t *, nmf_text_t text);
void nmf_literal_write_real(nmf_buffer_t *, double value);

#endif
