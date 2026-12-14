/* Legacy text read as UTF-8: Windows-1252 built in, other encodings through
 * the system's converter. */
#include "../adapters/libnmo/text_encoding.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(expr) do {                                                       \
    if (!(expr)) {                                                             \
        fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #expr);               \
        return false;                                                          \
    }                                                                          \
} while (0)

/* `text` in `encoding` reads as `expected`. */
static bool reads(const char *encoding, const char *text, const char *expected)
{
    nmf_text_decoder_t *decoder = NULL;
    CHECK(nmf_text_decoder_open(encoding, &decoder));
    nmf_buffer_t out = {0};
    nmf_text_decode(decoder, text, &out);
    nmf_text_decode(decoder, text, &out); /* No state carries over. */
    nmf_append(&out, "", 0);
    nmf_text_decoder_close(decoder);
    bool same = !out.failed && out.size == 2 * strlen(expected) && !strncmp(out.data, expected, strlen(expected)) &&
                !strncmp(out.data + strlen(expected), expected, strlen(expected));
    if (!same)
        fprintf(stderr, "%s: '%s' read as '%.*s'\n", encoding ? encoding : "default", expected,
                out.data ? (int)out.size : 0, out.data ? out.data : "");
    free(out.data);
    return same;
}

static bool decodes(void)
{
    /* Windows-1252: its own characters at 0x80 to 0x9f, undefined bytes as
     * U+FFFD. */
    CHECK(reads(NULL, "\xdc" "berblendung", "\xc3\x9c" "berblendung"));
    CHECK(reads(NULL, "Couldn\xb4t \x80\x81", "Couldn\xc2\xb4t \xe2\x82\xac\xef\xbf\xbd"));
    /* Encodings the system converts. */
    CHECK(reads("GBK", "\xd6\xd0\xce\xc4 ok", "\xe4\xb8\xad\xe6\x96\x87 ok"));
    CHECK(reads("Shift_JIS", "\x93\xfa\x96\x7b", "\xe6\x97\xa5\xe6\x9c\xac"));
    CHECK(reads("windows-1251", "\xcf\xf0\xe8", "\xd0\x9f\xd1\x80\xd0\xb8"));
    /* A lead byte with nothing after it does not stop the text. */
    CHECK(reads("GBK", "a\xd6", "a\xef\xbf\xbd"));
    /* Windows-1252 keeps characters already in UTF-8, even beside its own
     * bytes in one string; a byte that only starts one is its own. */
    CHECK(reads(NULL, "\xe4\xb8\xad \xdc \xc3\x9c", "\xe4\xb8\xad \xc3\x9c \xc3\x9c"));
    CHECK(reads(NULL, "\xc3 \xe4\xb8 \xed\xa0\x80", "\xc3\x83 \xc3\xa4\xc2\xb8 \xc3\xad\xc2\xa0\xe2\x82\xac"));
    CHECK(reads("windows-1252", "\xdc\xc3\x9c", "\xc3\x9c\xc3\x9c"));
    CHECK(reads("CP1252", "\x80", "\xe2\x82\xac"));
    /* The same names on every system, without regard to case, dashes or
     * underscores; a name means Microsoft's code page where systems differ. */
    CHECK(reads("gb2312", "\xd6\xd0", "\xe4\xb8\xad"));
    CHECK(reads("CP936", "\xd6\xd0", "\xe4\xb8\xad"));
    CHECK(reads("shift-jis", "\x87\x40", "\xe2\x91\xa0")); /* NEC's circled 1, in CP932 only. */
    CHECK(reads("SJIS", "\x93\xfa", "\xe6\x97\xa5"));
    CHECK(reads("Windows_1251", "\xcf", "\xd0\x9f"));
    CHECK(reads("latin1", "\xe9", "\xc3\xa9"));
    CHECK(reads("utf8", "\xe4\xb8\xad", "\xe4\xb8\xad"));
    const char *const unknown[] = {"no-such-encoding", "", "cp", "cp1x", "windows-70000", "ISO-2022-JP"};
    for (size_t i = 0; i < sizeof(unknown) / sizeof(*unknown); ++i) {
        nmf_text_decoder_t *decoder = NULL;
        CHECK(!nmf_text_decoder_open(unknown[i], &decoder) && !decoder);
    }
    return true;
}

int main(void)
{
    if (!decodes())
        return 1;
    puts("text encoding: ok");
    return 0;
}
