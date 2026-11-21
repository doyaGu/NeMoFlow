/* Source text to a syntax tree with one reported diagnostic, and back to
 * canonical text. */
#include "ast.h"
#include "frontend.h"

#include <string.h>

/* Parse into a syntax tree and report the first diagnostic on failure. */
static flow_ast_t *parse(const char *source, size_t size, nemoflow_diagnostic_t *report,
                         bool elaborated)
{
    if (!source) {
        flow_core_error(report, NEMOFLOW_INVALID_ARGUMENT, "E_FLOW_SOURCE: expected source text");
        return NULL;
    }
    flow_diagnostics_t diagnostics = {0};
    flow_source_t text = {NULL, source, size};
    const char *nul = memchr(source, 0, size);
    flow_ast_t *ast = NULL;
    if (nul) {
        size_t at = (size_t)(nul - source);
        flow_diagnostics_add(&diagnostics, FLOW_DIAGNOSTIC_SYNTAX, NULL, (flow_span_t){at, at + 1},
                             "The source contains a NUL byte");
    } else
        ast = elaborated ? flow_ast_parse_elaborated(text, &diagnostics)
                         : flow_ast_parse(text, &diagnostics);
    if (!ast)
        flow_diagnostics_report(&diagnostics, &text, report);
    flow_diagnostics_release(&diagnostics);
    return ast;
}
flow_ast_t *flow_core_parse_tree(const char *source, size_t size, nemoflow_diagnostic_t *report)
{
    return parse(source, size, report, false);
}
flow_ast_t *flow_core_parse_elaborated(const char *source, size_t size,
                                       nemoflow_diagnostic_t *report)
{
    return parse(source, size, report, true);
}
nemoflow_status_t flow_core_parse_entry(flow_sources_t *sources, const char *source, size_t size,
                                        nemoflow_diagnostic_t *report)
{
    flow_source_unit_t *entry = &sources->units[0];
    sources->count = 1;
    entry->tree = parse(source, size, report, false);
    if (!entry->tree)
        return report ? report->status : NEMOFLOW_INVALID_SOURCE;
    return NEMOFLOW_OK;
}
nemoflow_status_t nemoflow_format(const char *source, size_t size, char **out, size_t *out_size,
                                  nemoflow_diagnostic_t *report)
{
    nemoflow_diagnostic_t local = {0};
    nemoflow_diagnostic_t *diagnostic = report ? report : &local;
    *diagnostic = (nemoflow_diagnostic_t){0};
    if (out_size)
        *out_size = 0;
    if (!out)
        return flow_core_error(diagnostic, NEMOFLOW_INVALID_ARGUMENT,
                               "E_FLOW_SYNTAX: expected formatted text output");
    *out = NULL;
    flow_ast_t *ast = parse(source, size, diagnostic, false);
    if (!ast)
        return diagnostic->status;
    nemoflow_status_t status = flow_ast_print(ast, out, out_size);
    flow_ast_destroy(ast);
    if (status != NEMOFLOW_OK)
        return flow_core_error(diagnostic, status, "E_FLOW_SYNTAX: formatting allocation failed");
    return NEMOFLOW_OK;
}
