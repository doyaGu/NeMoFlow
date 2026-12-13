/* Legacy text as UTF-8 (text_encoding.h). */
#include "text_encoding.h"

#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <limits.h>
#include <windows.h>
#else
#include <errno.h>
#include <iconv.h>
#endif

static const char replacement[] = "\xef\xbf\xbd"; /* U+FFFD */

/* Windows-1252 for 0x80 to 0x9f; 0 for the bytes it leaves undefined. */
static const unsigned short cp1252_high[32] = {
    0x20ac, 0, 0x201a, 0x0192, 0x201e, 0x2026, 0x2020, 0x2021, 0x02c6, 0x2030, 0x0160, 0x2039, 0x0152, 0, 0x017d, 0,
    0, 0x2018, 0x2019, 0x201c, 0x201d, 0x2022, 0x2013, 0x2014, 0x02dc, 0x2122, 0x0161, 0x203a, 0x0153, 0, 0x017e, 0x0178};

static void decode_cp1252(const char *text, nmf_buffer_t *out)
{
    for (const unsigned char *c = (const unsigned char *)text; *c; ++c) {
        unsigned code = *c >= 0x80 && *c < 0xa0 ? cp1252_high[*c - 0x80] : *c;
        unsigned char bytes[3];
        size_t n = 0;
        if (!code) {
            nmf_append(out, replacement, 3);
            continue;
        }
        if (code < 0x80)
            bytes[n++] = (unsigned char)code;
        else if (code < 0x800) {
            bytes[n++] = (unsigned char)(0xc0 | code >> 6);
            bytes[n++] = (unsigned char)(0x80 | (code & 0x3f));
        } else {
            bytes[n++] = (unsigned char)(0xe0 | code >> 12);
            bytes[n++] = (unsigned char)(0x80 | (code >> 6 & 0x3f));
            bytes[n++] = (unsigned char)(0x80 | (code & 0x3f));
        }
        nmf_append(out, bytes, n);
    }
}

/* Each system's converter: converter_open is false when it has none for the
 * encoding; converter_decode appends `text` as UTF-8. */
#ifdef _WIN32

typedef UINT converter_t;

static bool converter_open(const char *name, converter_t *page)
{
    static const struct {
        const char *name;
        UINT page;
    } names[] = {
        {"utf-8", 65001}, {"utf8", 65001},
        {"gbk", 936}, {"gb2312", 936}, {"gb18030", 54936},
        {"big5", 950}, {"shift_jis", 932}, {"shift-jis", 932}, {"sjis", 932},
        {"euc-kr", 949}, {"euc-jp", 20932}, {"koi8-r", 20866}, {"koi8-u", 21866},
        {"iso-8859-1", 28591}, {"latin1", 28591}, {"iso-8859-2", 28592}, {"iso-8859-5", 28595},
        {"iso-8859-7", 28597}, {"iso-8859-9", 28599}, {"iso-8859-15", 28605},
    };
    for (size_t i = 0; i < sizeof(names) / sizeof(*names); ++i)
        if (!_stricmp(name, names[i].name)) {
            *page = names[i].page;
            return true;
        }
    /* windows-NNN or cpNNN, for a code page this system has. */
    const char *digits = !_strnicmp(name, "windows-", 8) ? name + 8 : !_strnicmp(name, "cp", 2) ? name + 2 : NULL;
    if (!digits || !*digits)
        return false;
    char *end = NULL;
    unsigned long number = strtoul(digits, &end, 10);
    CPINFO info;
    if (*end || number == 0 || number > 65535 || !GetCPInfo((UINT)number, &info))
        return false;
    *page = (UINT)number;
    return true;
}

/* `size` bytes of `text` appended as UTF-8; false, appending nothing, when
 * the conversion fails (with MB_ERR_INVALID_CHARS in `flags`: when they are
 * not whole characters of the code page). */
static bool convert(UINT page, DWORD flags, const char *text, int size, nmf_buffer_t *out)
{
    int wide = MultiByteToWideChar(page, flags, text, size, NULL, 0);
    if (wide <= 0)
        return false;
    WCHAR *units = malloc((size_t)wide * sizeof(*units));
    char *utf8 = NULL;
    int bytes = 0;
    if (units && MultiByteToWideChar(page, flags, text, size, units, wide) == wide)
        bytes = WideCharToMultiByte(CP_UTF8, 0, units, wide, NULL, 0, NULL, NULL);
    if (bytes > 0)
        utf8 = malloc((size_t)bytes);
    bool done = utf8 && WideCharToMultiByte(CP_UTF8, 0, units, wide, utf8, bytes, NULL, NULL) == bytes;
    if (done)
        nmf_append(out, utf8, (size_t)bytes);
    else if (!units || (bytes > 0 && !utf8))
        out->failed = true; /* Out of memory. */
    free(utf8);
    free(units);
    return done;
}

static void converter_decode(converter_t page, const char *text, nmf_buffer_t *out)
{
    size_t size = strlen(text);
    if (!size)
        return;
    if (size > INT_MAX) {
        out->failed = true;
        return;
    }
    if (convert(page, MB_ERR_INVALID_CHARS, text, (int)size, out))
        return;
    /* Code pages that cannot check their input convert as they are. */
    if (GetLastError() == ERROR_INVALID_FLAGS) {
        if (!convert(page, 0, text, (int)size, out))
            nmf_append(out, replacement, 3);
        return;
    }
    /* Character by character, the shortest whole one each time, as iconv
     * does: a sequence the code page does not define reads as U+FFFD. */
    for (size_t at = 0; at < size;) {
        size_t length = 1;
        while (length <= 4 && at + length <= size && !convert(page, MB_ERR_INVALID_CHARS, text + at, (int)length, out))
            ++length;
        if (length > 4 || at + length > size) {
            nmf_append(out, replacement, 3);
            length = 1;
        }
        at += length;
    }
}

static void converter_close(converter_t page)
{
    (void)page;
}

#else

typedef iconv_t converter_t;

static bool converter_open(const char *name, converter_t *converter)
{
    *converter = iconv_open("UTF-8", name);
    return *converter != (iconv_t)-1;
}

static void converter_decode(converter_t converter, const char *text, nmf_buffer_t *out)
{
    iconv(converter, NULL, NULL, NULL, NULL);
    char *in = (char *)text;
    size_t left = strlen(text);
    char chunk[256];
    while (left) {
        char *to = chunk;
        size_t room = sizeof(chunk);
        size_t done = iconv(converter, &in, &left, &to, &room);
        nmf_append(out, chunk, (size_t)(to - chunk));
        if (done != (size_t)-1 || errno == E2BIG)
            continue;
        /* A sequence the encoding does not define, or cut short. */
        nmf_append(out, replacement, 3);
        ++in;
        --left;
        iconv(converter, NULL, NULL, NULL, NULL);
    }
    char *to = chunk;
    size_t room = sizeof(chunk);
    iconv(converter, NULL, NULL, &to, &room);
    nmf_append(out, chunk, (size_t)(to - chunk));
}

static void converter_close(converter_t converter)
{
    iconv_close(converter);
}

#endif

struct nmf_text_decoder {
    bool builtin; /* Windows-1252 */
    converter_t converter;
};

bool nmf_text_decoder_open(const char *encoding, nmf_text_decoder_t **out)
{
    *out = NULL;
    nmf_text_decoder_t *d = calloc(1, sizeof(*d));
    if (!d)
        return false;
    d->builtin = !encoding;
    if (encoding && !converter_open(encoding, &d->converter)) {
        free(d);
        return false;
    }
    *out = d;
    return true;
}

void nmf_text_decode(nmf_text_decoder_t *d, const char *text, nmf_buffer_t *out)
{
    if (d->builtin)
        decode_cp1252(text, out);
    else
        converter_decode(d->converter, text, out);
}

void nmf_text_decoder_close(nmf_text_decoder_t *d)
{
    if (d && !d->builtin)
        converter_close(d->converter);
    free(d);
}
