/* Translate between the standalone language core and the libnmo edit API. */
#include "expand.h"
#ifdef NMF_UNIT_FRONTEND
#include "src/language/unit_link.h"
#endif
#include "structure.h"
#include "src/build/script.h"

#include <string.h>

nmo_status_t nmf_core_status(nmf_report_t *report, nmf_status_t status,
                               nmf_diagnostic_t *diagnostic)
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
    return nmf_report_core_error(report, codes[status], diagnostic);
}

nmo_status_t nmf_report_core_error(nmf_report_t *report, nmo_status_t code,
                                   nmf_diagnostic_t *diagnostic)
{
    if (code != NMO_OK && diagnostic) {
        nmo_last_error_setf((nmo_error_code_t)code, NMO_SEVERITY_ERROR, __FILE__, __LINE__, "%s",
                            diagnostic->detail ? diagnostic->detail : nmo_error_string(code));
        if (report) {
            nmf_report_clear_diagnostic(report);
            report->line = diagnostic->line;
            report->column = diagnostic->column;
            report->end_line = diagnostic->end_line;
            report->end_column = diagnostic->end_column;
            report->detail = diagnostic->detail;
            report->path = diagnostic->path;
            diagnostic->detail = diagnostic->path = NULL;
        }
    }
    nmf_diagnostic_release(diagnostic);
    return code;
}

nmo_status_t nmf_source_parse(nmf_source_t source, nmf_ast_t **out, nmf_report_t *report)
{
    nmf_diagnostic_t diagnostic = {0};
    nmf_status_t status = nmf_source_read(source, out, report ? &diagnostic : NULL);
    return nmf_core_status(report, status, &diagnostic);
}

nmo_status_t nmf_region_parse(const char *text, nmf_ast_t **out, nmf_report_t *report)
{
    nmf_diagnostic_t diagnostic = {0};
    nmf_status_t status = nmf_ast_parse(text, strlen(text), out, report ? &diagnostic : NULL);
    if (report && (status == NMF_INVALID_SOURCE || status == NMF_UNSUPPORTED)) {
        nmf_buffer_t wrapped = {0};
        nmf_printf(&wrapped,
                   "E_FLOW_MAP: invalid region source in ownership map (%s)",
                   diagnostic.detail ? diagnostic.detail : nmf_status_name(status));
        if (!wrapped.failed) {
            nmf_free(diagnostic.detail);
            diagnostic.detail = wrapped.data;
        } else
            nmf_free(wrapped.data);
    }
    return nmf_core_status(report, status, &diagnostic);
}

nmo_status_t nmf_source_print(const nmf_ast_t *tree, char **out, size_t *size)
{
    return nmf_core_status(NULL, nmf_ast_print_structure(tree, out, size), NULL);
}

nmo_status_t nmf_libnmo_format(const char *source, size_t size, char **out, size_t *out_size,
                             nmf_report_t *report)
{
    nmf_report_release(report);
    nmf_diagnostic_t diagnostic = {0};
    nmf_status_t status = nmf_ast_format(source, size, out, out_size, report ? &diagnostic : NULL);
    return nmf_core_status(report, status, &diagnostic);
}

nmo_status_t nmf_source_elaborate_ex(nmo_context_t *ctx, const nmf_sources_t *sources,
                                      nmf_realization_t realization, nmf_ast_t **out,
                                      nmf_report_t *report)
{
    const nmf_catalog_t catalog = nmf_libnmo_catalog(ctx);
    nmf_diagnostic_t diagnostic = {0};
#ifdef NMF_UNIT_FRONTEND
    nmf_sources_t edit;
    if (!sources->linked) {
        const nmf_ast_t *tree = sources->units[0].tree;
        for (size_t i = 0; i < tree->root_count; ++i) {
            const nmf_ast_root_t *r = tree->roots[i];
            if (r->kind != NMF_ROOT_OVERLAY && r->kind != NMF_ROOT_OBJECT_OVERLAY &&
                !(r->kind == NMF_ROOT_IMPORT && r->as.import.mount))
                continue;
            edit = *sources;
            nmf_status_t bound = nmf_link_edit(&edit, &diagnostic);
            if (bound != NMF_OK)
                return nmf_core_status(report, bound, &diagnostic);
            sources = &edit;
            break;
        }
    }
#endif
    nmf_status_t status =
        nmf_build_expand_ex(&catalog, sources, realization, out, report ? &diagnostic : NULL);
    nmo_status_t result = nmf_core_status(report, status, &diagnostic);
    if (result == NMO_OK && (result = nmf_report_source_warnings(report, *out)) != NMO_OK) {
        nmf_ast_destroy(*out);
        *out = NULL;
    }
    return result;
}

nmo_status_t nmf_source_elaborate(nmo_context_t *ctx, const nmf_sources_t *sources,
                                   nmf_ast_t **out, nmf_report_t *report)
{
    return nmf_source_elaborate_ex(ctx, sources, NMF_REALIZE_INLINE, out, report);
}
