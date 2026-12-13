#ifndef NMF_LIBNMO_TEXT_ENCODING_H
#define NMF_LIBNMO_TEXT_ENCODING_H

#include "src/model/common.h"

#include <stdbool.h>

/* Reads text a Virtools file keeps in a legacy encoding as UTF-8. With no
 * encoding named, Windows-1252, built in. A named one goes through the
 * system's converter: iconv on POSIX systems, the code pages of Windows
 * there (a common name such as GBK, Shift_JIS or windows-1251, or cpNNN). */
typedef struct nmf_text_decoder nmf_text_decoder_t;

/* False when the system has no converter for `encoding`, or out of memory. */
bool nmf_text_decoder_open(const char *encoding, nmf_text_decoder_t **out);
/* `text`, NUL-terminated, appended to `out` as UTF-8. A byte sequence the
 * encoding does not define reads as U+FFFD. */
void nmf_text_decode(nmf_text_decoder_t *, const char *text, nmf_buffer_t *out);
void nmf_text_decoder_close(nmf_text_decoder_t *);

#endif
