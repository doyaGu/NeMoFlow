#ifndef NMF_SYNTAX_H
#define NMF_SYNTAX_H

#include "common.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Syntax trees of the language. A tree is what one source says as written,
 * or what a program is after its sources are expanded (nmf_program_ast). */
typedef struct nmf_ast nmf_ast_t;

/* Select the language of subsequent calls on this thread, including imports
 * and lifted output. The default is the latest revision. Returns the previous
 * revision so a host can restore it after a compilation. */
typedef enum nmf_language_revision {
    NMF_LANGUAGE_CORE,
    NMF_LANGUAGE_GENERICS,
    NMF_LANGUAGE_VALUES
} nmf_language_revision_t;

nmf_language_revision_t nmf_language_select(nmf_language_revision_t revision);

/* Parse one source. Imports, templates and generated declarations stay as
 * written. The tree keeps its own copy of what it needs from the text. */
nmf_status_t nmf_ast_parse(const char *text, size_t size, nmf_ast_t **out,
                           nmf_diagnostic_t *diagnostic);

/* The tree as canonical source text. Original trees retain author comments;
 * expanded trees describe the generated program, without source trivia.
 * The terminator is not counted in `size`. Release with nmf_free. */
nmf_status_t nmf_ast_print(const nmf_ast_t *tree, char **out, size_t *size);

void nmf_ast_destroy(nmf_ast_t *tree);

/* Parse and print one source: its canonical form. */
nmf_status_t nmf_ast_format(const char *text, size_t size, char **out, size_t *out_size,
                            nmf_diagnostic_t *diagnostic);

#ifdef __cplusplus
}
#endif
#endif
