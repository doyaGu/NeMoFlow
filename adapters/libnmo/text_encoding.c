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

/* The length of the UTF-8 character of two to four bytes `c` starts, in
 * its shortest form and not a surrogate; 0 when it starts none. */
static size_t utf8_sequence(const unsigned char *c)
{
    size_t length = *c >= 0xc2 && *c <= 0xdf ? 2 : *c >= 0xe0 && *c <= 0xef ? 3 : *c >= 0xf0 && *c <= 0xf4 ? 4 : 0;
    for (size_t i = 1; i < length; ++i)
        if ((c[i] & 0xc0) != 0x80)
            return 0;
    if ((length == 3 && ((*c == 0xe0 && c[1] < 0xa0) || (*c == 0xed && c[1] >= 0xa0))) ||
        (length == 4 && ((*c == 0xf0 && c[1] < 0x90) || (*c == 0xf4 && c[1] >= 0x90))))
        return 0;
    return length;
}

/* Windows-1252, except that a character already in UTF-8 stays as it is:
 * a file may keep both, even in one string. Windows-1252 text that reads
 * as UTF-8 needs a letter such as Ã before a symbol of 0x80 to 0xbf. */
static void decode_cp1252(const char *text, nmf_buffer_t *out)
{
    for (const unsigned char *c = (const unsigned char *)text; *c; ++c) {
        const size_t sequence = utf8_sequence(c);
        if (sequence) {
            nmf_append(out, c, sequence);
            c += sequence - 1;
            continue;
        }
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

/* The encodings a name may give, the same on every system: what iconv calls
 * each, and its Windows code page. Names are compared without case, dashes,
 * underscores or spaces. windows-NNN and cpNNN name code page NNN, as CPNNN
 * to iconv. Where systems differ, the name means Microsoft's code page, as
 * a Virtools file written on Windows has it. */
static const struct encoding {
    const char *name;
    const char *iconv;
    unsigned page;
} encodings[] = {
    {"utf8", "UTF-8", 65001},       {"gbk", "CP936", 936},         {"gb2312", "CP936", 936},
    {"gb18030", "GB18030", 54936},  {"big5", "CP950", 950},        {"shiftjis", "CP932", 932},
    {"sjis", "CP932", 932},         {"windows31j", "CP932", 932},  {"euckr", "CP949", 949},
    {"eucjp", "EUC-JP", 20932},     {"koi8r", "KOI8-R", 20866},    {"koi8u", "KOI8-U", 21866},
    {"iso88591", "ISO-8859-1", 28591}, {"latin1", "ISO-8859-1", 28591}, {"iso88592", "ISO-8859-2", 28592},
    {"latin2", "ISO-8859-2", 28592}, {"iso88595", "ISO-8859-5", 28595}, {"iso88597", "ISO-8859-7", 28597},
    {"iso88599", "ISO-8859-9", 28599}, {"iso885915", "ISO-8859-15", 28605},
};

/* What `name` gives: its code page, and in `iconv_name`, NUL-terminated,
 * iconv's name for it; false for a name not in the table nor windows-NNN or
 * cpNNN. *page is 1252 for the built-in Windows-1252. Names are compared
 * without case, dashes, underscores or spaces. */
static bool find_encoding(const char *name, unsigned *page, nmf_buffer_t *iconv_name)
{
    nmf_buffer_t folded = {0};
    for (const char *c = name; *c; ++c)
        if (*c != '-' && *c != '_' && *c != ' ') {
            const char lower = *c >= 'A' && *c <= 'Z' ? (char)(*c - 'A' + 'a') : *c;
            nmf_append(&folded, &lower, 1);
        }
    nmf_append(&folded, "", 1);
    bool found = false;
    if (!folded.failed && folded.size > 1) {
        for (size_t i = 0; !found && i < sizeof(encodings) / sizeof(*encodings); ++i)
            if (!strcmp(folded.data, encodings[i].name)) {
                *page = encodings[i].page;
                nmf_printf(iconv_name, "%s", encodings[i].iconv);
                found = true;
            }
        const char *digits = !strncmp(folded.data, "windows", 7) ? folded.data + 7
                             : !strncmp(folded.data, "cp", 2)   ? folded.data + 2
                                                                : NULL;
        unsigned long number = 0;
        bool numeric = !found && digits && *digits && strlen(digits) <= 5;
        for (const char *d = digits; numeric && *d; ++d) {
            numeric = *d >= '0' && *d <= '9';
            number = number * 10 + (unsigned long)(*d - '0');
        }
        if (numeric && number && number <= 65535) {
            *page = (unsigned)number;
            nmf_printf(iconv_name, "CP%lu", number);
            found = true;
        }
    }
    nmf_append(iconv_name, "", 1);
    found &= !folded.failed && !iconv_name->failed;
    free(folded.data);
    return found;
}

/* Each system's converter: converter_open is false when it has none for the
 * encoding; converter_decode appends `text` as UTF-8. */
#ifdef _WIN32

typedef UINT converter_t;

static bool converter_open(unsigned number, const char *iconv_name, converter_t *page)
{
    (void)iconv_name;
    CPINFO info;
    if (number != 65001 && !GetCPInfo((UINT)number, &info))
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

static bool converter_open(unsigned number, const char *iconv_name, converter_t *converter)
{
    (void)number;
    *converter = iconv_open("UTF-8", iconv_name);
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
    unsigned page = 1252;
    nmf_buffer_t iconv_name = {0};
    bool ok = !encoding || find_encoding(encoding, &page, &iconv_name);
    /* Windows-1252, by name or by default, is built in, the same everywhere. */
    d->builtin = page == 1252;
    ok = ok && (d->builtin || converter_open(page, iconv_name.data, &d->converter));
    free(iconv_name.data);
    if (!ok) {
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
