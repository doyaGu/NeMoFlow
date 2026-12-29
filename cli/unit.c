/* Candidate frontend: one original file per tree, no document construction. */
#include "../src/language/frontend.h"
#include "../src/model/common.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int main(int argc, char **argv)
{
    if (argc != 3 || strcmp(argv[1], "format")) {
        fprintf(stderr, "usage: nemoflow-unit format FILE\n");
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
