/* Candidate frontend: one original file per tree, no document construction. */
#include "../src/language/frontend.h"
#include "../src/model/common.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "nmf/export.h"

static int generate(const char *data, const char *dir)
{
    nmf_library_set_t *set = NULL;
    nmf_diagnostic_t d = {0};
    if (nmf_export_generate_directory(data, &set, &d) != NMF_OK) {
        fprintf(stderr, "%s\n", d.detail ? d.detail : "library generation failed");
        nmf_diagnostic_release(&d);
        return 2;
    }
    bool ok = true;
    for (size_t i = 0; ok && i < nmf_library_set_count(set); ++i) {
        const nmf_library_text_t *unit = nmf_library_set_item(set, i);
        nmf_buffer_t path = {0};
        nmf_printf(&path, "%s/%s.nmf", dir, unit->name);
        FILE *file = path.failed || strpbrk(unit->name, "/\\:") ? NULL : fopen(path.data, "wbx");
        ok = file && fwrite(unit->text, 1, unit->size, file) == unit->size;
        if (file && fclose(file))
            ok = false;
        if (!ok)
            fprintf(stderr, "Cannot create %s.nmf in %s (use an empty directory)\n", unit->name, dir);
        free(path.data);
    }
    nmf_library_set_destroy(set);
    return ok ? 0 : 2;
}

int main(int argc, char **argv)
{
    if (argc == 4 && !strcmp(argv[1], "generate"))
        return generate(argv[2], argv[3]);
    if (argc != 3 || strcmp(argv[1], "format")) {
        fprintf(stderr, "usage: nemoflow-unit format FILE | generate DATA_DIR LIBRARY_DIR\n");
        return 1;
    }
    nmf_buffer_t input = {0};
    nmf_ast_t *tree = NULL;
    nmf_diagnostic_t d = {0};
    char *text = NULL;
    size_t size = 0;
    nmf_status_t status = nmf_file_read(argv[2], SIZE_MAX - 1, &input);
    if (status == NMF_OK)
        status = nmf_syntax_read((nmf_source_t){argv[2], input.data, input.size}, &tree, &d);
    if (status == NMF_OK)
        status = nmf_ast_print(tree, &text, &size);
    if (status == NMF_OK)
        fwrite(text, 1, size, stdout);
    else
        fprintf(stderr, "%s:%zu:%zu: %s\n", argv[2], d.line, d.column, d.detail ? d.detail : "cannot read source");
    nmf_diagnostic_release(&d);
    nmf_ast_destroy(tree);
    free(input.data);
    free(text);
    return status == NMF_OK ? 0 : 2;
}
