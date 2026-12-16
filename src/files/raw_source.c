/* `.raw.nmf` source companions, checked by the digest their source holds: read, write, and reassembly. */
#include "raw_source.h"
#include "artifact.h"
#include "../language/ast.h"
#include "../language/lexer.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* A source's companion: `X.nmf` keeps it in `X.raw.nmf`, any other name in
 * the name with `.raw.nmf` after it. The source's first line holds its
 * digest. With `digest`, the name an older decompile gave it instead,
 * `X.nmf.DIGEST.raw.nmf`. */
static char *raw_path(const char *source, const char *digest)
{
    nmf_buffer_t path = {0};
    const size_t length = strlen(source);
    if (digest)
        nmf_printf(&path, "%s.%s.raw.nmf", source, digest);
    else if (length > 4 && !strcmp(source + length - 4, ".nmf"))
        nmf_printf(&path, "%.*s.raw.nmf", (int)(length - 4), source);
    else
        nmf_printf(&path, "%s.raw.nmf", source);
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

    if (!raw->data || raw->size <= sizeof(NMF_RAW_MAP_HEADER) - 1 ||
        memcmp(raw->data, NMF_RAW_MAP_HEADER, sizeof(NMF_RAW_MAP_HEADER) - 1))
        return nmf_core_error(diagnostic, NMF_INVALID_ARGUMENT,
                              "E_FLOW_RAW_SIDECAR: expected a raw token map");
    char digest[65];
    nmf_sha256(raw->data, raw->size, digest);
    char *companion = raw_path(path, NULL);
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
    /* Publish the reference after its payload: a source left from before
     * reports the companion's digest as a mismatch until written again. */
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

/* A line `include "PATH";` at the start of a line of a source stands for
 * the text of PATH, relative to the source's folder, so that one source
 * may be kept in several files. The text is put in its place before
 * anything reads the source; an included file includes nothing itself. */
static const char include_word[] = "include \"";

static bool include_line(const char *line, const char *end, const char **path, size_t *size)
{
    const size_t word = sizeof(include_word) - 1;
    if ((size_t)(end - line) < word || memcmp(line, include_word, word))
        return false;
    const char *p = line + word, *close = p;
    while (close < end && *close != '"' && *close != '\\' && *close != '\n')
        ++close;
    if (close == end || *close != '"' || close == p)
        return false;
    const char *rest = close + 1;
    if (rest == end || *rest != ';')
        return false;
    for (++rest; rest < end && *rest != '\n'; ++rest)
        if (*rest != ' ' && *rest != '\t' && *rest != '\r')
            return false;
    *path = p;
    *size = (size_t)(close - p);
    return true;
}

static nmf_status_t expand_includes(const nmf_fs_t *fs, const char *source_path, const char *text,
                                    size_t size, nmf_buffer_t *out, nmf_diagnostic_t *diagnostic)
{
    const char *slash = strrchr(source_path, '/');
#ifdef _WIN32
    const char *back = strrchr(source_path, '\\');
    if (back && (!slash || back > slash))
        slash = back;
#endif
    const size_t folder = slash ? (size_t)(slash - source_path) + 1 : 0;
    const char *end = text + size;
    for (const char *line = text; line < end;) {
        const char *next = memchr(line, '\n', (size_t)(end - line));
        next = next ? next + 1 : end;
        const char *name;
        size_t length;
        if (!include_line(line, end, &name, &length)) {
            nmf_append(out, line, (size_t)(next - line));
            line = next;
            continue;
        }
        if (name[0] == '/' || memchr(name, ':', length))
            return nmf_core_error(diagnostic, NMF_INVALID_SOURCE,
                                  "E_FLOW_INCLUDE: include \"%.*s\" must name a file relative to %s",
                                  (int)length, name, source_path);
        nmf_buffer_t path = {0}, included = {0};
        nmf_append(&path, source_path, folder);
        nmf_append(&path, name, length);
        nmf_append(&path, "", 1);
        if (path.failed)
            return NMF_OUT_OF_MEMORY;
        nmf_status_t status = nmf_file_read_buffer(fs, path.data, SIZE_MAX, &included);
        if (status != NMF_OK)
            status = nmf_core_error(diagnostic, status, "E_FLOW_INCLUDE: cannot read %s", path.data);
        for (const char *l = included.data, *e = included.data + included.size; status == NMF_OK && l < e;) {
            const char *n = memchr(l, '\n', (size_t)(e - l));
            n = n ? n + 1 : e;
            const char *inner;
            size_t inner_length;
            if (include_line(l, e, &inner, &inner_length))
                status = nmf_core_error(diagnostic, NMF_INVALID_SOURCE,
                                        "E_FLOW_INCLUDE: %s includes a file itself; only the main source may",
                                        path.data);
            l = n;
        }
        if (status == NMF_OK) {
            nmf_append(out, included.data, included.size);
            if (included.size && included.data[included.size - 1] != '\n')
                nmf_append(out, "\n", 1);
        }
        free(included.data);
        free(path.data);
        if (status != NMF_OK)
            return status;
        line = next;
    }
    return out->failed ? NMF_OUT_OF_MEMORY : NMF_OK;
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
    nmf_token_place_t place = {0};
    size_t copied = 0;
    for (; range < end; ++range) {
        if ((size_t)(end - range) < sizeof(marker) - 1 || memcmp(range, marker, sizeof(marker) - 1))
            return NMF_HOST_FAILED;
        range += sizeof(marker) - 1;
        nmf_token_place_t at;
        size_t before, length;
        if (!range_number(&range, end, ' ', &at.boundaries) || !range_number(&range, end, ' ', &at.offset) ||
            at.boundaries < place.boundaries ||
            (at.boundaries == place.boundaries && at.offset < place.offset) ||
            !range_number(&range, end, ' ', &before) || !range_number(&range, end, '\n', &length) ||
            !length || length >= (size_t)(end - range) || range[length] != '\n')
            return NMF_HOST_FAILED;
        while ((place.boundaries < at.boundaries ||
                (place.boundaries == at.boundaries && place.offset < at.offset)) &&
               !lex.error && lex.kind != NMF_TOKEN_END) {
            nmf_token_place_step(&place, lex.kind);
            nmf_lexer_next(&lex);
        }
        if (lex.error || place.boundaries != at.boundaries || place.offset != at.offset ||
            lex.span.begin < copied)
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
    bool includes = false;
    for (const char *line = source->data, *end = source->data + source->size; line && line < end && !includes;) {
        const char *name, *next = memchr(line, '\n', (size_t)(end - line));
        size_t length;
        includes = include_line(line, end, &name, &length);
        line = next ? next + 1 : end;
    }
    if (includes) {
        nmf_buffer_t expanded = {0};
        status = expand_includes(fs, path, source->data, source->size, &expanded, diagnostic);
        if (status != NMF_OK) {
            free(expanded.data);
            return status;
        }
        free(source->data);
        *source = expanded;
    }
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
    char *companion = raw_path(path, NULL), *older = raw_path(path, expected);
    if (!companion || !older) {
        free(companion);
        free(older);
        return NMF_OUT_OF_MEMORY;
    }
    if (fs->path_kind(fs->user, companion) != NMF_PATH_REGULAR &&
        fs->path_kind(fs->user, older) == NMF_PATH_REGULAR) {
        free(companion);
        companion = older;
        older = NULL;
    }
    free(older);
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
        static const char map[] = NMF_RAW_MAP_HEADER, prefix[] = NMF_RAW_MAP_PREFIX;
        if (raw.size >= sizeof(map) - 1 && !memcmp(raw.data, map, sizeof(map) - 1))
            status = reassemble_map(start, (size_t)(end - start), raw.data + sizeof(map) - 1,
                                    raw.data + raw.size, &joined);
        else if (raw.size >= sizeof(prefix) - 1 && !memcmp(raw.data, prefix, sizeof(prefix) - 1))
            status = nmf_core_error(diagnostic, NMF_INVALID_SOURCE,
                                    "E_FLOW_RAW_SIDECAR: %s comes from an older decompile; decompile again",
                                    companion);
        else
            status = NMF_HOST_FAILED;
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
