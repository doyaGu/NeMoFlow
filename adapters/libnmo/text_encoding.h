#ifndef NMF_LIBNMO_TEXT_ENCODING_H
#define NMF_LIBNMO_TEXT_ENCODING_H

#include "src/model/common.h"

#include <stdbool.h>

/* Reads text a Virtools file keeps in a legacy encoding as UTF-8. With no
 * encoding named, or Windows-1252 named, Windows-1252, built in, where a
 * character already in UTF-8 stays as it is. Another goes through the
 * system's converter: iconv on POSIX systems, the code pages of Windows
 * there. The names are the same on every system: UTF-8, GBK (or GB2312),
 * GB18030, Big5, Shift_JIS (or SJIS, Windows-31J), EUC-KR, EUC-JP, KOI8-R,
 * KOI8-U, ISO-8859-1 (or Latin1), -2 (Latin2), -5, -7, -9, -15, and
 * windows-NNN or cpNNN for code page NNN, without regard to case, dashes or
 * underscores. Where systems differ, a name means Microsoft's code page. */
typedef struct nmf_text_decoder nmf_text_decoder_t;

/* False when the system has no converter for `encoding`, or out of memory. */
bool nmf_text_decoder_open(const char *encoding, nmf_text_decoder_t **out);
/* `text`, NUL-terminated, appended to `out` as UTF-8. A byte sequence the
 * encoding does not define reads as U+FFFD. */
void nmf_text_decode(nmf_text_decoder_t *, const char *text, nmf_buffer_t *out);
void nmf_text_decoder_close(nmf_text_decoder_t *);

#endif
