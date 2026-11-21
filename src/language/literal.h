#ifndef NEMOFLOW_LANGUAGE_LITERAL_H
#define NEMOFLOW_LANGUAGE_LITERAL_H

#include "../model/arena.h"
#include "../model/common.h"

/* Scalar spellings shared by the parser and the printers. Strings use JSON
 * escapes and must be valid UTF-8; reals print in their shortest form that
 * reads back to the same binary64 value. */

/* Decode a quoted string token, quotes included. False on a bad escape or
 * encoding, or when the arena is exhausted. */
bool flow_literal_decode_string(flow_arena_t *, const char *token, size_t size, flow_text_t *out);
void flow_literal_write_string(flow_buffer_t *, flow_text_t text);
void flow_literal_write_real(flow_buffer_t *, double value);

#endif
