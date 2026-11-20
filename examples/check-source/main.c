#include <nemoflow/core.h>

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

static char *read_source(const char *path, size_t *size)
{
    FILE *file = fopen(path, "rb");
    if (!file)
        return NULL;

    char *text = NULL;
    if (fseek(file, 0, SEEK_END) == 0) {
        long end = ftell(file);
        if (end >= 0 && (uintmax_t)end < SIZE_MAX && fseek(file, 0, SEEK_SET) == 0) {
            *size = (size_t)end;
            text = malloc(*size + 1);
            if (text && fread(text, 1, *size, file) != *size) {
                free(text);
                text = NULL;
            }
            if (text)
                text[*size] = '\0';
        }
    }
    fclose(file);
    return text;
}

int main(int argc, char **argv)
{
    if (argc != 2) {
        fprintf(stderr, "Usage: %s SOURCE.nmf\n", argv[0]);
        return EXIT_FAILURE;
    }

    size_t size = 0;
    char *text = read_source(argv[1], &size);
    if (!text) {
        fprintf(stderr, "Could not read %s\n", argv[1]);
        return EXIT_FAILURE;
    }

    /* The core resolves paths relative to a virtual source root. */
    const nemoflow_source_t source = {.path = "main.nmf", .text = text, .size = size};
    nemoflow_program_t *program = NULL;
    nemoflow_diagnostic_t diagnostic;
    nemoflow_status_t status = nemoflow_analyze(&source, 1, &program, &diagnostic);
    free(text);
    if (status != NEMOFLOW_OK) {
        fprintf(stderr, "%s:%zu:%zu: %s\n", argv[1], diagnostic.line, diagnostic.column,
                diagnostic.detail[0] ? diagnostic.detail : "Analysis failed");
        return EXIT_FAILURE;
    }

    printf("%s: checked behaviors: %zu\n", argv[1], nemoflow_program_behavior_count(program));
    nemoflow_program_destroy(program);
    return EXIT_SUCCESS;
}
