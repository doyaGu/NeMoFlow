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
bool nmf_literal_valid_utf8(nmf_text_t text);
nmf_text_t nmf_literal_encode_bytes(nmf_arena_t *, const void *data, size_t size);
void nmf_literal_write_string(nmf_buffer_t *, nmf_text_t text);
void nmf_literal_write_real(nmf_buffer_t *, double value);
/* A binary32 in the fewest digits that read back as it, a whole one as an
 * integer. */
void nmf_literal_write_float(nmf_buffer_t *, float value);
/* An angle, `90deg`. */
void nmf_literal_write_degrees(nmf_buffer_t *, double degrees);
/* Whether a text is shaped like an identifier: a letter or `_`, then
 * letters, digits and `_`. */
bool nmf_literal_word(nmf_text_t text);
/* Whether a name reads back unquoted: shaped like an identifier and not a
 * reserved word. A declared name is written bare when it does, quoted
 * otherwise. */
bool nmf_literal_plain_name(nmf_text_t name);
void nmf_literal_write_name(nmf_buffer_t *, nmf_text_t name);
/* A reference without its `&`: a path's names joined by dots when each is
 * plain, else the whole text quoted, then `.in["port"]` or `.out["port"]`
 * when `port` is not NULL. */
void nmf_literal_write_ref(nmf_buffer_t *, nmf_text_t path, const nmf_text_t *port, bool output);

#endif
