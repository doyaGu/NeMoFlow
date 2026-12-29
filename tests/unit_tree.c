/* Compare parsed structure, not just repeated formatter output. */
#include "tree_dump.h"
#include <stdio.h>

static char *dump(const char *source, size_t size, char **formatted, size_t *length)
{
    nmf_ast_t *tree = NULL;
    if (nmf_ast_parse(source, size, &tree, NULL) != NMF_OK)
        return NULL;
    yyjson_mut_doc *doc = tree_dump_mode(tree, true);
    char *json = doc ? yyjson_mut_write(doc, 0, NULL) : NULL;
    yyjson_mut_doc_free(doc);
    if (formatted && nmf_ast_print(tree, formatted, length) != NMF_OK) {
        free(json);
        json = NULL;
    }
    nmf_ast_destroy(tree);
    return json;
}

int main(int argc, char **argv)
{
    if (argc < 2)
        return 1;
    for (int i = 1; i < argc; ++i) {
        nmf_buffer_t input = {0};
        if (nmf_file_read(argv[i], SIZE_MAX - 1, &input) != NMF_OK)
            return 1;
        char *text = NULL;
        size_t size = 0;
        char *before = dump(input.data, input.size, &text, &size);
        char *after = before ? dump(text, size, NULL, NULL) : NULL;
        bool same = before && after && !strcmp(before, after);
        free(before);
        free(after);
        free(input.data);
        nmf_free(text);
        if (!same) {
            fprintf(stderr, "AST round trip failed for %s\n", argv[i]);
            return 1;
        }
    }
    return 0;
}
