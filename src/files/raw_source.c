/* Content-addressed `.raw.nmf` source companion read, write, and reassembly. */
#include "raw_source.h"
#include "artifact.h"
#include "../language/ast.h"
#include "../language/lexer.h"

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

static bool same_file(const nmf_fs_t *fs, const char *one, const char *two)
{
    if (!one || !two)
        return false;
    if (!strcmp(one, two))
        return true;
    return fs && fs->same_file && fs->same_file(fs->user, one, two);
}

nmf_status_t nmf_file_write_source_buffer(const nmf_fs_t *fs, const char *path,
                                          const char *base_path, const char *text, size_t size,
                                          const nmf_buffer_t *raw, nmf_diagnostic_t *diagnostic)
{
    if (!fs || !path || (size && !text))
        return NMF_INVALID_ARGUMENT;
    if (same_file(fs, path, base_path))
        return nmf_core_error(diagnostic, NMF_INVALID_ARGUMENT,
                              "Decompile output must not overwrite base");
    if (!raw || !raw->size)
        return nmf_fs_write(fs, path, text, size);

    char digest[65];
    nmf_sha256(raw->data, raw->size, digest);
    char *companion = raw_path(path, digest);
    if (!companion)
        return NMF_OUT_OF_MEMORY;
    nmf_buffer_t source = {0};
    nmf_printf(&source, NMF_RAW_HEADER "%s\n", digest);
    nmf_append(&source, text, size);
    nmf_status_t status = source.failed ? NMF_OUT_OF_MEMORY : NMF_OK;
    if (status == NMF_OK && (same_file(fs, companion, base_path) || same_file(fs, companion, path)))
        status = nmf_core_error(diagnostic, NMF_INVALID_ARGUMENT,
                                "E_FLOW_RAW_SIDECAR: companion would overwrite the input or output");
    if (status == NMF_OK)
        status = nmf_fs_write(fs, companion, raw->data, raw->size);
    /* Publish the reference after its content-addressed payload. Older
     * versions of the source keep referencing their own immutable payload. */
    if (status == NMF_OK)
        status = nmf_fs_write(fs, path, source.data, source.size);
    free(source.data);
    free(companion);
    return status;
}

nmf_status_t nmf_file_source_write(const nmf_fs_t *fs, const char *path, const char *base_path,
                                   const char *text, size_t size, const char *raw_text,
                                   size_t raw_size, nmf_diagnostic_t *diagnostic)
{
    nmf_diagnostic_release(diagnostic);
    nmf_buffer_t raw = {.data = (char *)raw_text, .size = raw_size};
    return nmf_file_write_source_buffer(fs, path, base_path, text, size, raw_size ? &raw : NULL,
                                        diagnostic);
}

static nmf_status_t reassemble_markers(const char *line, const char *end, const nmf_buffer_t *raw,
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
            const char *line_end =
                newline && newline > number && newline[-1] == '\r' ? newline - 1 : newline;
            if (number == tail || *number < '0' || *number > '9' || tail != line_end ||
                errno == ERANGE || !size || size > raw->size - offset)
                return NMF_HOST_FAILED;
            nmf_append(text, raw->data + offset, (size_t)size);
            offset += (size_t)size;
        } else {
            nmf_append(text, line, (size_t)(next - line));
        }
        line = next;
    }
    if (text->failed)
        return NMF_OUT_OF_MEMORY;
    return offset == raw->size ? NMF_OK : NMF_HOST_FAILED;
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

static nmf_status_t reassemble_map(const char *source, size_t size, const char *range,
                                   const char *end, nmf_buffer_t *text)
{
    static const char marker[] = NMF_RAW_MAP_RANGE;
    if (range == end)
        return NMF_HOST_FAILED;
    nmf_lexer_t lex;
    nmf_lexer_start(&lex, (nmf_source_t){.text = source, .size = size});
    size_t token = 0, copied = 0;
    for (; range < end; ++range) {
        if ((size_t)(end - range) < sizeof(marker) - 1 || memcmp(range, marker, sizeof(marker) - 1))
            return NMF_HOST_FAILED;
        range += sizeof(marker) - 1;
        size_t at, before, length;
        if (!range_number(&range, end, ' ', &at) || at < token ||
            !range_number(&range, end, ' ', &before) || !range_number(&range, end, '\n', &length) ||
            !length || length >= (size_t)(end - range) || range[length] != '\n')
            return NMF_HOST_FAILED;
        while (token < at && !lex.error && lex.kind != NMF_TOKEN_END) {
            nmf_lexer_next(&lex);
            ++token;
        }
        if (lex.error || token != at || lex.span.begin < copied)
            return NMF_HOST_FAILED;
        /* Restore the original indent when it exists. With reformatted
         * input, stop at the first non-indent character in this line. */
        size_t offset = lex.span.begin;
        while (before && offset > copied &&
               (source[offset - 1] == ' ' || source[offset - 1] == '\t')) {
            --offset;
            --before;
        }
        nmf_append(text, source + copied, offset - copied);
        nmf_append(text, range, length);
        copied = offset;
        range += length;
    }
    nmf_append(text, source + copied, size - copied);
    return text->failed ? NMF_OUT_OF_MEMORY : NMF_OK;
}

nmf_status_t nmf_file_read_source_buffer(const nmf_fs_t *fs, const char *path,
                                         const char *output_path, nmf_buffer_t *source,
                                         nmf_diagnostic_t *diagnostic)
{
    static const char header[] = NMF_RAW_HEADER;
    if (!fs || !path || !source)
        return NMF_INVALID_ARGUMENT;
    nmf_status_t status = nmf_file_read_buffer(fs, path, SIZE_MAX, source);
    if (status != NMF_OK)
        return status;
    if (source->size < sizeof(header) - 1 || memcmp(source->data, header, sizeof(header) - 1))
        return NMF_OK;
    const char *digest = source->data + sizeof(header) - 1;
    if (source->size < sizeof(header) + 64 || strspn(digest, "0123456789abcdef") != 64)
        return nmf_core_error(diagnostic, NMF_HOST_FAILED,
                              "E_FLOW_RAW_SIDECAR: invalid SHA-256 header");
    const char *newline = digest + 64;
    if (*newline == '\r')
        ++newline;
    if (*newline != '\n')
        return nmf_core_error(diagnostic, NMF_HOST_FAILED,
                              "E_FLOW_RAW_SIDECAR: invalid SHA-256 header");
    char expected[65], actual[65];
    memcpy(expected, digest, 64);
    expected[64] = 0;
    char *companion = raw_path(path, expected);
    if (!companion)
        return NMF_OUT_OF_MEMORY;
    nmf_buffer_t raw = {0}, joined = {0};
    if (same_file(fs, companion, output_path)) {
        status = nmf_core_error(diagnostic, NMF_INVALID_ARGUMENT,
                                "Output must not overwrite the raw companion");
    } else {
        status = nmf_file_read_buffer(fs, companion, SIZE_MAX, &raw);
        if (status == NMF_OK) {
            nmf_sha256(raw.data, raw.size, actual);
            if (strcmp(expected, actual) || !raw.size)
                status = nmf_core_error(diagnostic, NMF_HOST_FAILED,
                                        "E_FLOW_RAW_SIDECAR: SHA-256 mismatch for %s", companion);
        } else {
            status = nmf_core_error(diagnostic, status, "E_FLOW_RAW_SIDECAR: cannot read %s",
                                    companion);
        }
    }
    if (status == NMF_OK) {
        const char *start = newline + 1, *end = source->data + source->size;
        static const char map[] = NMF_RAW_MAP_HEADER;
        if (raw.size >= sizeof(map) - 1 && !memcmp(raw.data, map, sizeof(map) - 1))
            status = reassemble_map(start, (size_t)(end - start), raw.data + sizeof(map) - 1,
                                    raw.data + raw.size, &joined);
        else
            status = reassemble_markers(start, end, &raw, &joined);
        if (status == NMF_HOST_FAILED)
            nmf_core_error(diagnostic, status, "E_FLOW_RAW_SIDECAR: invalid byte ranges for %s",
                           companion);
    }
    if (status == NMF_OK) {
        free(source->data);
        *source = joined;
    } else {
        free(joined.data);
    }
    free(raw.data);
    free(companion);
    return status;
}

nmf_status_t nmf_file_source_read(const nmf_fs_t *fs, const char *path, const char *output_path,
                                  char **out_text, size_t *out_size, nmf_diagnostic_t *diagnostic)
{
    nmf_diagnostic_release(diagnostic);
    if (out_text)
        *out_text = NULL;
    if (out_size)
        *out_size = 0;
    if (!fs || !path || !out_text)
        return NMF_INVALID_ARGUMENT;
    nmf_buffer_t source = {0};
    nmf_status_t status = nmf_file_read_source_buffer(fs, path, output_path, &source, diagnostic);
    if (status != NMF_OK) {
        free(source.data);
        return status;
    }
    size_t len = source.size;
    nmf_append(&source, "", 1);
    if (source.failed) {
        free(source.data);
        return NMF_OUT_OF_MEMORY;
    }
    *out_text = source.data;
    if (out_size)
        *out_size = len;
    return NMF_OK;
}

nmf_status_t nmf_file_source_sha256(const nmf_fs_t *fs, const char *path, char out_hex[65],
                                    nmf_diagnostic_t *diagnostic)
{
    nmf_diagnostic_release(diagnostic);
    if (!fs || !path || !out_hex)
        return NMF_INVALID_ARGUMENT;
    nmf_buffer_t source = {0};
    nmf_status_t status = nmf_file_read_source_buffer(fs, path, NULL, &source, diagnostic);
    if (status == NMF_OK)
        nmf_sha256(source.data, source.size, out_hex);
    free(source.data);
    return status;
}
