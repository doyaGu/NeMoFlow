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

/* A line `    KEY: bytes_file("PATH")` and its rest, `;` or `,`, stands for
 * the bytes of PATH, relative to the source's folder, as a byte literal. */
static const char bytes_file_word[] = "bytes_file(\"";

static bool bytes_file_line(const char *line, const char *end, size_t *head, const char **path,
                            size_t *size, const char **rest)
{
    const char *p = line;
    while (p < end && (*p == ' ' || *p == '\t'))
        ++p;
    const char *key = p;
    while (p < end && ((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') || (*p >= '0' && *p <= '9') || *p == '_'))
        ++p;
    if (p == key || end - p < 2 || p[0] != ':' || p[1] != ' ')
        return false;
    p += 2;
    const size_t word = sizeof(bytes_file_word) - 1;
    if ((size_t)(end - p) < word || memcmp(p, bytes_file_word, word))
        return false;
    *head = (size_t)(p - line);
    const char *name = p + word, *close = name;
    while (close < end && *close != '"' && *close != '\\' && *close != '\n')
        ++close;
    if (close == name || end - close < 2 || close[0] != '"' || close[1] != ')')
        return false;
    const char *after = close + 2;
    if (after < end && (*after == ';' || *after == ','))
        ++after;
    for (const char *q = after; q < end && *q != '\n'; ++q)
        if (*q != ' ' && *q != '\t' && *q != '\r')
            return false;
    *path = name;
    *size = (size_t)(close - name);
    *rest = close + 2;
    return true;
}

/* The folder part of a path, with its last separator. */
static size_t folder_of(const char *path)
{
    const char *slash = strrchr(path, '/');
#ifdef _WIN32
    const char *back = strrchr(path, '\\');
    if (back && (!slash || back > slash))
        slash = back;
#endif
    return slash ? (size_t)(slash - path) + 1 : 0;
}

static bool blank(char c) { return c == ' ' || c == '\t' || c == '\r'; }
static bool word_start(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_'; }
static bool word_char(char c) { return word_start(c) || (c >= '0' && c <= '9'); }

/* A `use "path"(Name: value, ...);` line: the template at `path` with the
 * values given for its parameters. */
typedef struct use_line {
    size_t indent;
    const char *path;
    size_t path_size;
    const char *arguments, *arguments_end; /* Inside the parentheses; NULL for none. */
} use_line_t;

static const char use_word[] = "use \"";

static bool parse_use(const char *line, const char *end, use_line_t *use)
{
    const char *p = line;
    while (p < end && (*p == ' ' || *p == '\t'))
        ++p;
    const size_t word = sizeof(use_word) - 1;
    if ((size_t)(end - p) < word || memcmp(p, use_word, word))
        return false;
    use->indent = (size_t)(p - line);
    p += word;
    use->path = p;
    while (p < end && *p != '"' && *p != '\\' && *p != '\n')
        ++p;
    if (p == end || *p != '"' || p == use->path)
        return false;
    use->path_size = (size_t)(p - use->path);
    ++p;
    use->arguments = use->arguments_end = NULL;
    if (p < end && *p == '(') {
        use->arguments = ++p;
        int depth = 0;
        bool quoted = false;
        for (; p < end && *p != '\n'; ++p) {
            if (quoted) {
                if (*p == '\\' && p + 1 < end && p[1] != '\n')
                    ++p;
                else if (*p == '"')
                    quoted = false;
            } else if (*p == '"')
                quoted = true;
            else if (*p == '(' || *p == '[' || *p == '{')
                ++depth;
            else if ((*p == ')' || *p == ']' || *p == '}') && depth)
                --depth;
            else if (*p == ')')
                break;
        }
        if (p == end || *p != ')')
            return false;
        use->arguments_end = p++;
    }
    if (p == end || *p != ';')
        return false;
    for (++p; p < end && *p != '\n'; ++p)
        if (!blank(*p))
            return false;
    return true;
}

static bool separator(char c)
{
#ifdef _WIN32
    if (c == '\\')
        return true;
#endif
    return c == '/';
}

static bool ascii_alpha(char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

/* Length of a path's filesystem root prefix (/, C:\, C:, or \\server\share\). */
static size_t root_prefix(const char *path, size_t size)
{
    if (size >= 2 && ascii_alpha(path[0]) && path[1] == ':')
        return size >= 3 && (path[2] == '/' || path[2] == '\\') ? 3 : 2;
    if (size >= 2 && path[0] == '\\' && path[1] == '\\') {
        size_t i = 2;
        while (i < size && path[i] != '\\' && path[i] != '/')
            ++i;
        if (i < size) {
            ++i;
            while (i < size && path[i] != '\\' && path[i] != '/')
                ++i;
            if (i < size)
                ++i;
        }
        return i;
    }
    if (size >= 1 && separator(path[0]))
        return 1;
    return 0;
}

/* Advance block-comment and string state across one line. */
static void advance_lex_state(const char *line, const char *end, bool *in_comment, bool *in_string)
{
    for (const char *p = line; p < end; ++p) {
        if (*in_comment) {
            if (*p == '*' && p + 1 < end && p[1] == '/') {
                *in_comment = false;
                ++p;
            }
        } else if (*in_string) {
            if (*p == '\\' && p + 1 < end)
                ++p;
            else if (*p == '"')
                *in_string = false;
        } else if (*p == '/' && p + 1 < end && p[1] == '/') {
            break;
        } else if (*p == '/' && p + 1 < end && p[1] == '*') {
            *in_comment = true;
            ++p;
        } else if (*p == '"') {
            *in_string = true;
        }
    }
}

/* A file a source names relative to its own folder, or to the nearest
 * folder above it that has it; `*missing` when none has. */
static nmf_status_t find_template(const nmf_fs_t *fs, const char *source_path, const char *name, size_t length,
                                  nmf_buffer_t *found, bool *missing)
{
    *missing = false;
    if (!fs->path_kind) {
        *missing = true;
        return NMF_OK;
    }
    const size_t root = root_prefix(source_path, strlen(source_path));
    for (size_t folder = folder_of(source_path);;) {
        found->size = 0;
        nmf_append(found, source_path, folder);
        nmf_append(found, name, length);
        nmf_append(found, "", 1);
        if (found->failed)
            return NMF_OUT_OF_MEMORY;
        if (fs->path_kind(fs->user, found->data) == NMF_PATH_REGULAR)
            return NMF_OK;
        if (folder <= root) {
            *missing = true;
            return NMF_OK;
        }
        /* The folder above: drop the name before the last separator. */
        size_t up = folder - 1;
        while (up > root && !separator(source_path[up - 1]))
            --up;
        if (folder - 1 - up == 2 && source_path[up] == '.' && source_path[up + 1] == '.') {
            *missing = true;
            return NMF_OK;
        }
        folder = up;
    }
}

typedef struct argument {
    const char *name, *value;
    size_t name_size, value_size;
    bool used;
} argument_t;

static nmf_status_t use_error(nmf_diagnostic_t *diagnostic, const char *source_path, const use_line_t *use,
                              const char *what)
{
    return nmf_core_error(diagnostic, NMF_INVALID_SOURCE, "E_FLOW_USE: use \"%.*s\" in %s: %s",
                          (int)use->path_size, use->path, source_path, what);
}

/* The arguments of a use line, `Name: value` separated by commas. */
static nmf_status_t parse_arguments(const use_line_t *use, argument_t **out, size_t *count, const char *source_path,
                                    nmf_diagnostic_t *diagnostic)
{
    *out = NULL;
    *count = 0;
    size_t capacity = 0;
    for (const char *p = use->arguments; p && p < use->arguments_end;) {
        while (p < use->arguments_end && blank(*p))
            ++p;
        if (p == use->arguments_end)
            break;
        argument_t a = {.name = p};
        while (p < use->arguments_end && word_char(*p))
            ++p;
        a.name_size = (size_t)(p - a.name);
        while (p < use->arguments_end && blank(*p))
            ++p;
        if (!a.name_size || !word_start(*a.name) || p == use->arguments_end || *p != ':') {
            free(*out);
            return use_error(diagnostic, source_path, use, "expected Name: value arguments");
        }
        ++p;
        while (p < use->arguments_end && blank(*p))
            ++p;
        a.value = p;
        int depth = 0;
        bool quoted = false;
        for (; p < use->arguments_end; ++p) {
            if (quoted) {
                if (*p == '\\' && p + 1 < use->arguments_end)
                    ++p;
                else if (*p == '"')
                    quoted = false;
            } else if (*p == '"')
                quoted = true;
            else if (*p == '(' || *p == '[' || *p == '{')
                ++depth;
            else if ((*p == ')' || *p == ']' || *p == '}') && depth)
                --depth;
            else if (*p == ',' && !depth)
                break;
        }
        const char *value_end = p;
        while (value_end > a.value && blank(value_end[-1]))
            --value_end;
        a.value_size = (size_t)(value_end - a.value);
        if (!a.value_size) {
            free(*out);
            return use_error(diagnostic, source_path, use, "an argument has no value");
        }
        for (size_t i = 0; i < *count; i++)
            if ((*out)[i].name_size == a.name_size && !memcmp((*out)[i].name, a.name, a.name_size)) {
                free(*out);
                return use_error(diagnostic, source_path, use, "an argument is given twice");
            }
        if (*count == capacity) {
            capacity = capacity ? 2 * capacity : 8;
            argument_t *grown = realloc(*out, capacity * sizeof(*grown));
            if (!grown) {
                free(*out);
                return NMF_OUT_OF_MEMORY;
            }
            *out = grown;
        }
        (*out)[(*count)++] = a;
        if (p < use->arguments_end)
            ++p;
    }
    return NMF_OK;
}

static const char template_word[] = "template ";

/* The body of a template file, its lines between `template Name(A, B) {`
 * and the last `}`, and its parameters checked against `arguments`. */
static nmf_status_t template_body(const char *text, size_t size, argument_t *arguments, size_t count,
                                  const char **body, const char **body_end, const char *source_path,
                                  const use_line_t *use, nmf_diagnostic_t *diagnostic)
{
    const char *end = text + size, *line = text;
    bool in_comment = false;
    for (; line < end;) {
        const char *next = memchr(line, '\n', (size_t)(end - line));
        next = next ? next + 1 : end;
        const char *p = line;
        for (;;) {
            if (in_comment) {
                while (p + 1 < next && !(p[0] == '*' && p[1] == '/'))
                    ++p;
                if (p + 1 >= next) {
                    p = next;
                    break;
                }
                p += 2;
                in_comment = false;
                continue;
            }
            while (p < next && (blank(*p) || *p == '\n'))
                ++p;
            if (p + 1 < next && p[0] == '/' && p[1] == '*') {
                p += 2;
                in_comment = true;
                continue;
            }
            break;
        }
        if (p == next || (next - p >= 2 && p[0] == '/' && p[1] == '/')) {
            line = next;
            continue;
        }
        line = p;
        break;
    }
    const size_t word = sizeof(template_word) - 1;
    if ((size_t)(end - line) < word || memcmp(line, template_word, word))
        return use_error(diagnostic, source_path, use, "the file does not start with template Name(...) {");
    const char *p = line + word;
    while (p < end && word_char(*p))
        ++p;
    while (p < end && blank(*p))
        ++p;
    size_t parameters = 0;
    if (p < end && *p == '(') {
        ++p;
        for (;;) {
            while (p < end && blank(*p))
                ++p;
            if (p < end && *p == ')')
                break;
            if (p < end && *p == '$')
                ++p;
            const char *name = p;
            while (p < end && word_char(*p))
                ++p;
            if (p == name || !word_start(*name))
                return use_error(diagnostic, source_path, use, "the template's parameters are not names");
            bool given = false;
            for (size_t i = 0; i < count; i++)
                if (arguments[i].name_size == (size_t)(p - name) && !memcmp(arguments[i].name, name, (size_t)(p - name))) {
                    if (arguments[i].used)
                        return use_error(diagnostic, source_path, use, "a template declares a parameter twice");
                    arguments[i].used = given = true;
                }
            if (!given)
                return use_error(diagnostic, source_path, use, "a template parameter has no argument");
            ++parameters;
            while (p < end && blank(*p))
                ++p;
            if (p < end && *p == ',')
                ++p;
            else if (p == end || *p != ')')
                return use_error(diagnostic, source_path, use, "expected ',' or ')' between template parameters");
        }
        ++p;
    }
    while (p < end && blank(*p))
        ++p;
    if (p == end || *p != '{')
        return use_error(diagnostic, source_path, use, "the file does not start with template Name(...) {");
    for (++p; p < end && *p != '\n'; ++p)
        if (!blank(*p))
            return use_error(diagnostic, source_path, use, "the template line must end after {");
    *body = p < end ? p + 1 : end;
    const char *last = end;
    while (last > *body && (last[-1] == '\n' || blank(last[-1])))
        --last;
    if (last == *body || last[-1] != '}')
        return use_error(diagnostic, source_path, use, "the template does not end with }");
    --last;
    while (last > *body && blank(last[-1]))
        --last;
    *body_end = last;
    bool all_used = parameters == count;
    for (size_t i = 0; i < count; i++)
        all_used = all_used && arguments[i].used;
    if (!all_used)
        return use_error(diagnostic, source_path, use, "an argument names no parameter of the template");
    return NMF_OK;
}

/* The template's body with each $Name outside strings and comments
 * replaced by its argument, each line indented as the use line and without
 * the template's own indentation of four spaces. */
static nmf_status_t expand_use(const nmf_fs_t *fs, const char *source_path, const char *line,
                               const use_line_t *use, nmf_buffer_t *out, nmf_diagnostic_t *diagnostic)
{
    if (use->path[0] == '/' || use->path[0] == '\\' || memchr(use->path, ':', use->path_size))
        return use_error(diagnostic, source_path, use, "template path must be relative");
    argument_t *arguments = NULL;
    size_t count = 0;
    nmf_status_t status = parse_arguments(use, &arguments, &count, source_path, diagnostic);
    if (status != NMF_OK)
        return status;
    nmf_buffer_t path = {0}, text = {0};
    bool missing = false;
    status = find_template(fs, source_path, use->path, use->path_size, &path, &missing);
    if (status == NMF_OK && missing)
        status = use_error(diagnostic, source_path, use, "no such file here or in a folder above");
    if (status == NMF_OK) {
        status = nmf_file_read_buffer(fs, path.data, SIZE_MAX, &text);
        if (status != NMF_OK)
            status = nmf_core_error(diagnostic, status, "E_FLOW_USE: cannot read %s", path.data);
    }
    const char *body = NULL, *body_end = NULL;
    if (status == NMF_OK)
        status = template_body(text.data, text.size, arguments, count, &body, &body_end, source_path, use,
                               diagnostic);
    bool in_comment = false, in_string = false;
    for (const char *l = body; status == NMF_OK && l && l < body_end;) {
        const char *n = memchr(l, '\n', (size_t)(body_end - l));
        const char *e = n ? n : body_end;
        const char *trail = e;
        if (!in_string) {
            for (size_t k = 0; k < 4 && l < e && *l == ' '; k++)
                ++l;
            while (trail > l && blank(trail[-1]))
                --trail;
            if (trail > l)
                nmf_append(out, line, use->indent);
        }
        for (const char *p = l; p < trail; ++p) {
            if (in_comment) {
                if (*p == '*' && p + 1 < trail && p[1] == '/') {
                    nmf_append(out, p, 2);
                    ++p;
                    in_comment = false;
                } else
                    nmf_append(out, p, 1);
                continue;
            }
            if (in_string) {
                if (*p == '\\' && p + 1 < trail)
                    nmf_append(out, p++, 1);
                else if (*p == '"')
                    in_string = false;
                nmf_append(out, p, 1);
                continue;
            }
            if (*p == '"') {
                in_string = true;
                nmf_append(out, p, 1);
                continue;
            }
            if (*p == '/' && p + 1 < trail && p[1] == '/') {
                nmf_append(out, p, (size_t)(trail - p));
                break;
            }
            if (*p == '/' && p + 1 < trail && p[1] == '*') {
                in_comment = true;
                nmf_append(out, p, 2);
                ++p;
                continue;
            }
            if (*p != '$' || p + 1 == trail || !word_start(p[1])) {
                nmf_append(out, p, 1);
                continue;
            }
            const char *name = ++p;
            while (p < trail && word_char(*p))
                ++p;
            const argument_t *a = NULL;
            for (size_t i = 0; i < count && !a; i++)
                if (arguments[i].name_size == (size_t)(p - name) && !memcmp(arguments[i].name, name, (size_t)(p - name)))
                    a = &arguments[i];
            if (!a) {
                status = use_error(diagnostic, source_path, use, "the template names a parameter it does not declare");
                break;
            }
            nmf_append(out, a->value, a->value_size);
            --p;
        }
        nmf_append(out, "\n", 1);
        l = n ? n + 1 : body_end;
    }
    if (status == NMF_OK) {
        const char *word = NULL, *inner_name, *inner_rest;
        size_t inner_length, inner_head;
        use_line_t inner;
        bool scan_comment = false, scan_string = false;
        for (const char *l = body; !word && l && l < body_end;) {
            const char *n = memchr(l, '\n', (size_t)(body_end - l));
            n = n ? n + 1 : body_end;
            const char *code = l;
            while (code < n && blank(*code))
                ++code;
            if (!scan_comment && !scan_string &&
                (parse_use(l, n, &inner) || include_line(code, n, &inner_name, &inner_length) ||
                 bytes_file_line(l, n, &inner_head, &inner_name, &inner_length, &inner_rest)))
                word = l;
            advance_lex_state(l, n, &scan_comment, &scan_string);
            l = n;
        }
        if (word)
            status = use_error(diagnostic, source_path, use, "a template may not include or use another file");
    }
    free(text.data);
    free(path.data);
    free(arguments);
    return out->failed ? NMF_OUT_OF_MEMORY : status;
}

/* A source's text with each use line replaced by its template's body and,
 * in the main source (`main`), each include line by the included file's
 * text, itself with its use lines replaced. */
static const char hex_digits[] = "0123456789abcdef";

static nmf_status_t expand_bytes_file(const nmf_fs_t *fs, const char *source_path, const char *line,
                                      size_t head, const char *name, size_t length, const char *rest,
                                      const char *next, nmf_buffer_t *out, nmf_diagnostic_t *diagnostic)
{
    if (name[0] == '/' || name[0] == '\\' || memchr(name, ':', length))
        return nmf_core_error(diagnostic, NMF_INVALID_SOURCE,
                              "E_FLOW_INCLUDE: bytes_file(\"%.*s\") must name a file relative to %s",
                              (int)length, name, source_path);
    nmf_buffer_t path = {0}, data = {0};
    nmf_append(&path, source_path, folder_of(source_path));
    nmf_append(&path, name, length);
    nmf_append(&path, "", 1);
    if (path.failed) {
        free(path.data);
        return NMF_OUT_OF_MEMORY;
    }
    nmf_status_t status = nmf_file_read_buffer(fs, path.data, SIZE_MAX, &data);
    if (status != NMF_OK)
        status = nmf_core_error(diagnostic, status, "E_FLOW_INCLUDE: cannot read %s", path.data);
    if (status == NMF_OK) {
        nmf_append(out, line, head);
        nmf_append(out, "bytes\"", 6);
        for (size_t i = 0; i < data.size && !out->failed; ++i) {
            unsigned char x = (unsigned char)data.data[i];
            char pair[2] = {hex_digits[x >> 4], hex_digits[x & 15]};
            nmf_append(out, pair, 2);
        }
        nmf_append(out, "\"", 1);
        nmf_append(out, rest, (size_t)(next - rest));
        status = out->failed ? NMF_OUT_OF_MEMORY : NMF_OK;
    }
    free(data.data);
    free(path.data);
    return status;
}

static nmf_status_t expand_source(const nmf_fs_t *fs, const char *source_path, const char *text, size_t size,
                                  bool main, nmf_buffer_t *out, nmf_diagnostic_t *diagnostic)
{
    const size_t folder = folder_of(source_path);
    const char *end = text + size;
    bool in_comment = false, in_string = false;
    for (const char *line = text; line < end;) {
        const char *next = memchr(line, '\n', (size_t)(end - line));
        next = next ? next + 1 : end;
        const char *name;
        size_t length;
        use_line_t use;
        if (!in_comment && !in_string && parse_use(line, next, &use)) {
            nmf_status_t status = expand_use(fs, source_path, line, &use, out, diagnostic);
            if (status != NMF_OK)
                return status;
            line = next;
            continue;
        }
        size_t head;
        const char *rest;
        if (!in_comment && !in_string && bytes_file_line(line, next, &head, &name, &length, &rest)) {
            nmf_status_t status = expand_bytes_file(fs, source_path, line, head, name, length, rest, next,
                                                    out, diagnostic);
            if (status != NMF_OK)
                return status;
            line = next;
            continue;
        }
        if (in_comment || in_string || !include_line(line, next, &name, &length)) {
            nmf_append(out, line, (size_t)(next - line));
            advance_lex_state(line, next, &in_comment, &in_string);
            line = next;
            continue;
        }
        if (!main)
            return nmf_core_error(diagnostic, NMF_INVALID_SOURCE,
                                  "E_FLOW_INCLUDE: %s includes a file itself; only the main source may",
                                  source_path);
        if (name[0] == '/' || name[0] == '\\' || memchr(name, ':', length))
            return nmf_core_error(diagnostic, NMF_INVALID_SOURCE,
                                  "E_FLOW_INCLUDE: include \"%.*s\" must name a file relative to %s",
                                  (int)length, name, source_path);
        nmf_buffer_t path = {0}, included = {0};
        nmf_append(&path, source_path, folder);
        nmf_append(&path, name, length);
        nmf_append(&path, "", 1);
        if (path.failed) {
            free(path.data);
            return NMF_OUT_OF_MEMORY;
        }
        nmf_status_t status = nmf_file_read_buffer(fs, path.data, SIZE_MAX, &included);
        if (status != NMF_OK)
            status = nmf_core_error(diagnostic, status, "E_FLOW_INCLUDE: cannot read %s", path.data);
        if (status == NMF_OK)
            status = expand_source(fs, path.data, included.data, included.size, false, out, diagnostic);
        if (status == NMF_OK && included.size && included.data[included.size - 1] != '\n')
            nmf_append(out, "\n", 1);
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
    bool includes = false, in_comment = false, in_string = false;
    for (const char *line = source->data, *end = source->data + source->size; line && line < end && !includes;) {
        const char *name, *next = memchr(line, '\n', (size_t)(end - line));
        const char *line_end = next ? next + 1 : end;
        size_t length;
        use_line_t use;
        size_t head;
        const char *rest;
        if (!in_comment && !in_string)
            includes = include_line(line, line_end, &name, &length) || parse_use(line, line_end, &use) ||
                       bytes_file_line(line, line_end, &head, &name, &length, &rest);
        if (!includes)
            advance_lex_state(line, line_end, &in_comment, &in_string);
        line = line_end;
    }
    if (includes) {
        nmf_buffer_t expanded = {0};
        status = expand_source(fs, path, source->data, source->size, true, &expanded, diagnostic);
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
    if (fs->path_kind && fs->path_kind(fs->user, companion) != NMF_PATH_REGULAR &&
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

/* Make each missing folder of `folder` (which ends in a separator). */
static nmf_status_t make_folders(const nmf_fs_t *fs, const char *folder, size_t size)
{
    if (!fs->path_kind || !fs->make_directory)
        return NMF_HOST_FAILED;
    nmf_buffer_t part = {0};
    nmf_status_t status = NMF_OK;
    const size_t root = root_prefix(folder, size);
    const size_t start = root ? root : 1;
    for (size_t i = start; i <= size && status == NMF_OK; ++i) {
        if (i == root || (i < size && !separator(folder[i])))
            continue;
        part.size = 0;
        nmf_append(&part, folder, i);
        nmf_append(&part, "", 1);
        if (part.failed)
            status = NMF_OUT_OF_MEMORY;
        else if (fs->path_kind(fs->user, part.data) == NMF_PATH_MISSING &&
                 fs->make_directory(fs->user, part.data) != 0)
            status = NMF_HOST_FAILED;
    }
    free(part.data);
    return status;
}

static const char geometry_field[] = "    geometry: bytes\"";

static char folded(char c)
{
    return c >= 'A' && c <= 'Z' ? (char)(c - 'A' + 'a') : c;
}

/* Whether `names` (each ended by a NUL) holds `name`, letter case aside. */
static bool folded_member(const nmf_buffer_t *names, const char *name, size_t size)
{
    for (const char *u = names->data, *end = names->data + names->size; u && u < end;) {
        size_t n = strlen(u);
        bool same = n == size;
        for (size_t k = 0; same && k < n; ++k)
            same = folded(u[k]) == folded(name[k]);
        if (same)
            return true;
        u += n + 1;
    }
    return false;
}

nmf_status_t nmf_file_split_geometry(const nmf_fs_t *fs, const char *source_path, const char *dir,
                                     const char *text, size_t size, nmf_buffer_t *out,
                                     nmf_diagnostic_t *diagnostic)
{
    if (!fs || !source_path || !dir || !*dir || !out || (size && !text))
        return NMF_INVALID_ARGUMENT;
    size_t dir_size = strlen(dir);
    while (dir_size && (dir[dir_size - 1] == '/' || dir[dir_size - 1] == '\\'))
        --dir_size;
    if (!dir_size || dir[0] == '/' || dir[0] == '\\' || memchr(dir, ':', dir_size) ||
        memchr(dir, '"', dir_size) || memchr(dir, '\n', dir_size) || memchr(dir, '\r', dir_size))
        return nmf_core_error(diagnostic, NMF_INVALID_ARGUMENT,
                              "--geometry must name a folder relative to the source");
    nmf_buffer_t folder = {0}, dir_norm = {0}, file = {0}, data = {0}, used = {0}, mesh = {0}, name = {0};
    for (size_t i = 0; i < dir_size; ++i) {
        char c = dir[i] == '\\' ? '/' : dir[i];
        nmf_append(&dir_norm, &c, 1);
    }
    nmf_append(&folder, source_path, folder_of(source_path));
    nmf_append(&folder, dir_norm.data, dir_norm.size);
    nmf_append(&folder, "/", 1);
    nmf_status_t status = folder.failed || dir_norm.failed ? NMF_OUT_OF_MEMORY : NMF_OK;
    bool made = false;
    const char *end = text + size;
    for (const char *line = text; status == NMF_OK && line < end;) {
        const char *next = memchr(line, '\n', (size_t)(end - line));
        next = next ? next + 1 : end;
        size_t length = (size_t)(next - line);
        static const char object[] = "object ";
        if (length > sizeof(object) && !memcmp(line, object, sizeof(object) - 1)) {
            /* `object NAME: Mesh {` or `object "NAME": Mesh {` names the geometry that follows. */
            const char *name_p = line + sizeof(object) - 1, *colon = NULL;
            if (*name_p == '"') {
                const char *q = name_p + 1;
                while (q < next && *q != '"' && *q != '\n') {
                    if (*q == '\\' && q + 1 < next)
                        ++q;
                    ++q;
                }
                if (q < next && *q == '"' && q + 1 < next && q[1] == ':')
                    colon = q + 1;
            } else {
                colon = memchr(name_p, ':', (size_t)(next - name_p));
            }
            static const char kind[] = ": Mesh {";
            mesh.size = 0;
            if (colon && (size_t)(next - colon) >= sizeof(kind) - 1 && !memcmp(colon, kind, sizeof(kind) - 1)) {
                for (const char *c = name_p; c < colon; ++c)
                    if (word_char(*c) || *c == '-')
                        nmf_append(&mesh, c, 1);
                if (!mesh.size)
                    nmf_append(&mesh, "mesh", 4);
            }
        } else if (length >= 1 && line[0] == '}') {
            mesh.size = 0;
        }
        const size_t prefix = sizeof(geometry_field) - 1;
        const char *close = length > prefix && !memcmp(line, geometry_field, prefix)
                                ? memchr(line + prefix, '"', (size_t)(next - line - prefix)) : NULL;
        if (!close || !mesh.size || ((size_t)(close - line - prefix)) % 2) {
            nmf_append(out, line, length);
            line = next;
            continue;
        }
        /* A name no other mesh of the source has, letter case aside. */
        for (unsigned n = 1;; ++n) {
            name.size = 0;
            nmf_append(&name, mesh.data, mesh.size);
            if (n > 1)
                nmf_printf(&name, "_%u", n);
            if (name.failed || !folded_member(&used, name.data, name.size))
                break;
        }
        nmf_append(&used, name.data, name.size);
        nmf_append(&used, "", 1);
        data.size = 0;
        for (const char *h = line + prefix; h + 1 < close; h += 2) {
            const char *hi = strchr(hex_digits, h[0]), *lo = strchr(hex_digits, h[1]);
            if (!hi || !lo || !h[0] || !h[1]) {
                status = NMF_INVALID_ARGUMENT;
                break;
            }
            char x = (char)(((hi - hex_digits) << 4) | (lo - hex_digits));
            nmf_append(&data, &x, 1);
        }
        file.size = 0;
        nmf_append(&file, folder.data, folder.size);
        nmf_append(&file, name.data, name.size);
        nmf_printf(&file, ".bin");
        nmf_append(&file, "", 1);
        if (status == NMF_OK && (file.failed || data.failed || used.failed || name.failed))
            status = NMF_OUT_OF_MEMORY;
        if (status == NMF_OK && !made) {
            status = make_folders(fs, folder.data, folder.size);
            made = status == NMF_OK;
            if (status != NMF_OK)
                nmf_core_error(diagnostic, status, "cannot make %s", folder.data);
        }
        if (status == NMF_OK) {
            status = nmf_fs_write(fs, file.data, data.data, data.size);
            if (status != NMF_OK)
                nmf_core_error(diagnostic, status, "cannot write %s", file.data);
        }
        nmf_printf(out, "    geometry: bytes_file(\"%.*s/%.*s.bin\")", (int)dir_norm.size, dir_norm.data,
                   (int)name.size, name.data);
        nmf_append(out, close + 1, (size_t)(next - close - 1));
        line = next;
    }
    if (status == NMF_OK && out->failed)
        status = NMF_OUT_OF_MEMORY;
    free(folder.data);
    free(dir_norm.data);
    free(file.data);
    free(data.data);
    free(used.data);
    free(mesh.data);
    free(name.data);
    return status;
}
