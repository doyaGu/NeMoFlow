/* Legacy edit entry points use the standalone language core. */
#include "expand.h"
#include "structure.h"
#include "../../src/build/script.h"

#include <string.h>

nmo_status_t nmf_core_status(nmf_report_t *report, nmf_status_t status,
                               const nmf_diagnostic_t *diagnostic)
{
    static const nmo_status_t codes[] = {
        [NMF_OK] = NMO_OK,
        [NMF_INVALID_ARGUMENT] = NMO_ERR_INVALID_ARGUMENT,
        [NMF_OUT_OF_MEMORY] = NMO_ERR_NOMEM,
        [NMF_INVALID_SOURCE] = NMO_ERR_VALIDATION_FAILED,
        [NMF_UNSUPPORTED] = NMO_ERR_NOT_SUPPORTED,
        [NMF_SOURCE_UNAVAILABLE] = NMO_ERR_CANT_READ_FILE,
        [NMF_HOST_FAILED] = NMO_ERR_INVALID_STATE,
    };
    nmo_status_t code = codes[status];
    if (code != NMO_OK && diagnostic->detail[0]) {
        if (report) {
            report->line = diagnostic->line;
            report->column = diagnostic->column;
        }
        return nmf_error(report, code, "%s", diagnostic->detail);
    }
    return code;
}

nmf_ast_t *nmf_source_parse(const char *source, size_t size, nmf_report_t *report)
{
    nmf_diagnostic_t diagnostic = {0};
    nmf_ast_t *tree = NULL;
    if (nmf_ast_parse(source, size, &tree, &diagnostic) != NMF_OK)
        nmf_core_status(report, diagnostic.status, &diagnostic);
    return tree;
}

/* The source text an ownership map keeps was printed by the NeMoFlow that
 * wrote the map; text that no longer parses comes from an older one. */
nmf_ast_t *nmf_region_parse(const char *text, nmf_report_t *report)
{
    nmf_diagnostic_t diagnostic = {0};
    nmf_ast_t *tree = NULL;
    if (nmf_ast_parse(text, strlen(text), &tree, &diagnostic) != NMF_OK) {
        const nmf_diagnostic_t quiet = {0};
        nmf_error(report, nmf_core_status(NULL, diagnostic.status, &quiet),
                  "E_FLOW_MAP: the ownership map was written by an older NeMoFlow and its stored "
                  "source no longer parses (%s)", diagnostic.detail);
    }
    return tree;
}

nmo_status_t nmf_source_print(const nmf_ast_t *tree, char **out, size_t *size)
{
    const nmf_diagnostic_t diagnostic = {0};
    return nmf_core_status(NULL, nmf_ast_print(tree, out, size), &diagnostic);
}

nmo_status_t nmf_libnmo_format(const char *source, size_t size, char **out, size_t *out_size,
                             nmf_report_t *report)
{
    if (!out)
        return NMO_ERR_INVALID_ARGUMENT;
    if (report)
        memset(report, 0, sizeof(*report));
    nmf_diagnostic_t diagnostic = {0};
    nmf_status_t status = nmf_ast_format(source, size, out, out_size, &diagnostic);
    return nmf_core_status(report, status, &diagnostic);
}

nmo_status_t nmf_source_elaborate(nmo_context_t *ctx, const nmf_sources_t *sources,
                                   nmf_ast_t **out, nmf_report_t *report)
{
    const nmf_catalog_t catalog = nmf_libnmo_catalog(ctx);
    nmf_diagnostic_t diagnostic = {0};
    return nmf_core_status(report, nmf_build_expand(&catalog, sources, out, &diagnostic),
                           &diagnostic);
}
