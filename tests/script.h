/* For tests: reading a file and cutting a line-oriented script into words. */
#ifndef NMF_TEST_SCRIPT_H
#define NMF_TEST_SCRIPT_H

#include "../src/model/common.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { WORDS = 40 };

static bool read_file(const char *path, char **data, size_t *size)
{
    FILE *f = fopen(path, "rb");
    if (!f)
        return false;
    nmf_buffer_t b = {0};
    char chunk[4096];
    size_t n;
    while ((n = fread(chunk, 1, sizeof(chunk), f)) > 0)
        nmf_append(&b, chunk, n);
    fclose(f);
    nmf_append(&b, "", 0);
    if (b.failed || !b.data) {
        free(b.data);
        return false;
    }
    *data = b.data;
    *size = b.size;
    return true;
}

/* The part of a path after its last separator; Windows has two of them. */
static inline const char *file_name(const char *path)
{
    const char *name = path;
    for (; *path; ++path)
        if (*path == '/' || *path == '\\')
            name = path + 1;
    return name;
}

static char *sibling(const char *path, const char *extension)
{
    const char *dot = strrchr(path, '.');
    size_t stem = dot ? (size_t)(dot - path) : strlen(path);
    char *out = malloc(stem + strlen(extension) + 1);
    if (out) {
        memcpy(out, path, stem);
        strcpy(out + stem, extension);
    }
    return out;
}

/* The next line of a text that is cut up in place; NULL at its end. */
static char *next_line(char **cursor)
{
    char *line = *cursor;
    if (!line || !*line)
        return NULL;
    char *end = strchr(line, '\n');
    *cursor = end ? end + 1 : line + strlen(line);
    if (end)
        *end = 0;
    size_t size = strlen(line);
    if (size && line[size - 1] == '\r')
        line[size - 1] = 0;
    return line;
}

/* Split a line into words; a quoted word may hold spaces. */
static size_t split(char *line, char *words[WORDS])
{
    size_t count = 0;
    for (char *p = line; *p && count < WORDS;) {
        while (*p == ' ' || *p == '\t' || *p == '\r')
            p++;
        if (!*p || *p == '#')
            break;
        if (*p == '"') {
            words[count++] = ++p;
            while (*p && *p != '"')
                p++;
        } else {
            words[count++] = p;
            while (*p && *p != ' ' && *p != '\t' && *p != '\r')
                p++;
        }
        if (*p)
            *p++ = 0;
    }
    return count;
}

#endif
