#include "internal.h"
#include "../../src/language/lexer.h"
#include "io/nmo_artifact_fs.h"

#include <errno.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

static char *raw_path(const char *source, const char *digest)
{
    nmf_buffer_t path = {0};
    nmf_printf(&path, "%s.%s.raw.nmf", source, digest);
    if (path.failed) {
        free(path.data);
        return NULL;
    }
    return path.data;
}

static bool same_file(const char *one, const char *two)
{
    return two && (!strcmp(one, two) || nmo_platform_same_file(one, two));
}

nmo_status_t nmf_write_source(const char *path, const char *base, const char *text, size_t size,
                              const nmf_buffer_t *raw, nmf_report_t *report)
{
    if (same_file(path, base))
        return nmf_error(report, NMO_ERR_INVALID_ARGUMENT, "Decompile output must not overwrite base");
    if (!raw->size)
        return nmf_write(path, text, size);

    char digest[65];
    nmf_sha256(raw->data, raw->size, digest);
    char *companion = raw_path(path, digest);
    if (!companion)
        return NMO_ERR_NOMEM;
    nmf_buffer_t source = {0};
    nmf_printf(&source, NMF_RAW_HEADER "%s\n", digest);
    nmf_append(&source, text, size);
    nmo_status_t status = source.failed ? NMO_ERR_NOMEM : NMO_OK;
    if (status == NMO_OK && (same_file(companion, base) || same_file(companion, path)))
        status = nmf_error(report, NMO_ERR_INVALID_ARGUMENT,
                            "E_FLOW_RAW_SIDECAR: companion would overwrite the input or output");
    if (status == NMO_OK)
        status = nmf_write(companion, raw->data, raw->size);
    /* Publish the reference after its content-addressed payload. Older
     * versions of the source keep referencing their own immutable payload. */
    if (status == NMO_OK)
        status = nmf_write(path, source.data, source.size);
    free(source.data);
    free(companion);
    return status;
}

static nmo_status_t reassemble_markers(const char *line, const char *end, const nmf_buffer_t *raw,
                                        nmf_buffer_t *text)
{
    static const char marker[] = NMF_RAW_REFERENCE;
    size_t offset = 0;
    while (line < end) {
        const char *newline = memchr(line, '\n', (size_t)(end - line));
        const char *next = newline ? newline + 1 : end;
        const char *content = line;
        while (content < next && (*content == ' ' || *content == '\t'))
            ++content;
        if ((size_t)(next - content) >= sizeof(marker) - 1 &&
            !memcmp(content, marker, sizeof(marker) - 1)) {
            const char *number = content + sizeof(marker) - 1;
            char *tail;
            errno = 0;
            unsigned long long size = strtoull(number, &tail, 10);
            const char *line_end = newline && newline > number && newline[-1] == '\r' ? newline - 1 : newline;
            if (number == tail || *number < '0' || *number > '9' ||
                tail != line_end || errno == ERANGE || !size || size > raw->size - offset)
                return NMO_ERR_INVALID_STATE;
            nmf_append(text, raw->data + offset, (size_t)size);
            offset += (size_t)size;
        } else {
            nmf_append(text, line, (size_t)(next - line));
        }
        line = next;
    }
    if (text->failed)
        return NMO_ERR_NOMEM;
    return offset == raw->size ? NMO_OK : NMO_ERR_INVALID_STATE;
}

static bool range_number(const char **cursor, const char *end, char separator, size_t *out)
{
    const char *p = *cursor;
    if (p == end || *p < '0' || *p > '9')
        return false;
    size_t value = 0;
    do {
        const unsigned digit = (unsigned)(*p - '0');
        if (value > (SIZE_MAX - digit) / 10)
            return false;
        value = value * 10 + digit;
        ++p;
    } while (p < end && *p >= '0' && *p <= '9');
    if (p == end || *p != separator)
        return false;
    *cursor = p + 1;
    *out = value;
    return true;
}

static nmo_status_t reassemble_map(const char *source, size_t size, const char *range,
                                    const char *end, nmf_buffer_t *text)
{
    static const char marker[] = NMF_RAW_MAP_RANGE;
    if (range == end)
        return NMO_ERR_INVALID_STATE;
    nmf_lexer_t lex;
    nmf_lexer_start(&lex, (nmf_source_t){.text = source, .size = size});
    size_t token = 0, copied = 0;
    for (; range < end; ++range) {
        if ((size_t)(end - range) < sizeof(marker) - 1 || memcmp(range, marker, sizeof(marker) - 1))
            return NMO_ERR_INVALID_STATE;
        range += sizeof(marker) - 1;
        size_t at, before, length;
        if (!range_number(&range, end, ' ', &at) || at < token ||
            !range_number(&range, end, ' ', &before) || !range_number(&range, end, '\n', &length) ||
            !length || length >= (size_t)(end - range) || range[length] != '\n')
            return NMO_ERR_INVALID_STATE;
        while (token < at && !lex.error && lex.kind != NMF_TOKEN_END) {
            nmf_lexer_next(&lex);
            ++token;
        }
        if (lex.error || token != at || lex.span.begin < copied)
            return NMO_ERR_INVALID_STATE;
        /* Restore the original indent when it exists. With reformatted
         * input, stop at the first non-indent character in this line. */
        size_t offset = lex.span.begin;
        while (before && offset > copied && (source[offset - 1] == ' ' || source[offset - 1] == '\t')) {
            --offset;
            --before;
        }
        nmf_append(text, source + copied, offset - copied);
        nmf_append(text, range, length);
        copied = offset;
        range += length;
    }
    nmf_append(text, source + copied, size - copied);
    return text->failed ? NMO_ERR_NOMEM : NMO_OK;
}

nmo_status_t nmf_read_source(const char *path, const char *output, nmf_buffer_t *source,
                             nmf_report_t *report)
{
    static const char header[] = NMF_RAW_HEADER;
    NMO_RETURN_IF_ERROR(nmf_read(path, source));
    if (source->size < sizeof(header) - 1 || memcmp(source->data, header, sizeof(header) - 1))
        return NMO_OK;
    const char *digest = source->data + sizeof(header) - 1;
    if (source->size < sizeof(header) + 64 ||
        strspn(digest, "0123456789abcdef") != 64)
        return nmf_error(report, NMO_ERR_INVALID_STATE, "E_FLOW_RAW_SIDECAR: invalid SHA-256 header");
    const char *newline = digest + 64;
    if (*newline == '\r')
        ++newline;
    if (*newline != '\n')
        return nmf_error(report, NMO_ERR_INVALID_STATE, "E_FLOW_RAW_SIDECAR: invalid SHA-256 header");
    char expected[65], actual[65];
    memcpy(expected, digest, 64);
    expected[64] = 0;
    char *companion = raw_path(path, expected);
    if (!companion)
        return NMO_ERR_NOMEM;
    nmf_buffer_t raw = {0}, joined = {0};
    nmo_status_t status;
    if (same_file(companion, output)) {
        status = nmf_error(report, NMO_ERR_INVALID_ARGUMENT, "Output must not overwrite the raw companion");
    } else {
        status = nmf_read(companion, &raw);
        if (status == NMO_OK) {
            nmf_sha256(raw.data, raw.size, actual);
            if (strcmp(expected, actual) || !raw.size)
                status = nmf_error(report, NMO_ERR_INVALID_STATE,
                                   "E_FLOW_RAW_SIDECAR: SHA-256 mismatch for %s", companion);
        } else {
            status = nmf_error(report, status, "E_FLOW_RAW_SIDECAR: cannot read %s", companion);
        }
    }
    if (status == NMO_OK) {
        const char *start = newline + 1, *end = source->data + source->size;
        static const char map[] = NMF_RAW_MAP_HEADER;
        if (raw.size >= sizeof(map) - 1 && !memcmp(raw.data, map, sizeof(map) - 1))
            status = reassemble_map(start, (size_t)(end - start), raw.data + sizeof(map) - 1,
                                    raw.data + raw.size, &joined);
        else
            status = reassemble_markers(start, end, &raw, &joined);
        if (status == NMO_ERR_INVALID_STATE)
            nmf_error(report, status, "E_FLOW_RAW_SIDECAR: invalid byte ranges for %s", companion);
    }
    if (status == NMO_OK) {
        free(source->data);
        *source = joined;
    } else {
        free(joined.data);
    }
    free(raw.data);
    free(companion);
    return status;
}

nmo_status_t nmf_source_sha256(const char *path, char digest[65], nmf_report_t *report)
{
    nmf_buffer_t source = {0};
    nmo_status_t status = nmf_read_source(path, NULL, &source, report);
    if (status == NMO_OK)
        nmf_sha256(source.data, source.size, digest);
    free(source.data);
    return status;
}
