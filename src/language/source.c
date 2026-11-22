/* Source text to a syntax tree with one reported diagnostic, and back to
 * canonical text. */
#include "ast.h"
#include "frontend.h"

#include <string.h>

/* Parse into a syntax tree and report the first diagnostic on failure. */
static nmf_ast_t *parse(const char *source, size_t size, nmf_diagnostic_t *report)
{
    if (!source) {
        nmf_core_error(report, NMF_INVALID_ARGUMENT, "E_FLOW_SOURCE: expected source text");
        return NULL;
    }
    nmf_diagnostics_t diagnostics = {0};
    nmf_source_t text = {NULL, source, size};
    const char *nul = memchr(source, 0, size);
    nmf_ast_t *ast = NULL;
    if (nul) {
        size_t at = (size_t)(nul - source);
        nmf_diagnostics_add(&diagnostics, NMF_DIAGNOSTIC_SYNTAX, NULL, (nmf_span_t){at, at + 1},
                             "The source contains a NUL byte");
    } else
        ast = nmf_syntax_parse(text, &diagnostics);
    if (!ast)
        nmf_diagnostics_report(&diagnostics, &text, report);
    nmf_diagnostics_release(&diagnostics);
    return ast;
}
nmf_status_t nmf_ast_parse(const char *text, size_t size, nmf_ast_t **out,
                           nmf_diagnostic_t *diagnostic)
{
    nmf_diagnostic_t local = {0};
    if (!diagnostic)
        diagnostic = &local;
    *diagnostic = (nmf_diagnostic_t){0};
    if (!out)
        return nmf_core_error(diagnostic, NMF_INVALID_ARGUMENT, "E_FLOW_SOURCE: expected a tree output");
    *out = parse(text, size, diagnostic);
    return *out ? NMF_OK : diagnostic->status;
}
nmf_status_t nmf_core_parse_entry(nmf_sources_t *sources, const char *source, size_t size,
                                  const nmf_libraries_t *libraries, nmf_diagnostic_t *report)
{
    nmf_source_unit_t *entry = &sources->units[0];
    sources->count = 1;
    nmf_status_t status = nmf_sources_standard(sources, libraries, report);
    if (status != NMF_OK)
        return status;
    entry->tree = parse(source, size, report);
    if (!entry->tree)
        return report ? report->status : NMF_INVALID_SOURCE;
    return NMF_OK;
}
nmf_status_t nmf_ast_format(const char *source, size_t size, char **out, size_t *out_size,
                            nmf_diagnostic_t *report)
{
    nmf_diagnostic_t local = {0};
    nmf_diagnostic_t *diagnostic = report ? report : &local;
    *diagnostic = (nmf_diagnostic_t){0};
    if (out_size)
        *out_size = 0;
    if (!out)
        return nmf_core_error(diagnostic, NMF_INVALID_ARGUMENT,
                               "E_FLOW_SYNTAX: expected formatted text output");
    *out = NULL;
    nmf_ast_t *ast = parse(source, size, diagnostic);
    if (!ast)
        return diagnostic->status;
    nmf_status_t status = nmf_ast_print(ast, out, out_size);
    nmf_ast_destroy(ast);
    if (status != NMF_OK)
        return nmf_core_error(diagnostic, status, "E_FLOW_SYNTAX: formatting allocation failed");
    return NMF_OK;
}
