/* Legacy edit entry points use the standalone language core. */
#include "nemoflow_expand.h"
#include "nemoflow_native.h"
#include "nemoflow_rtl.h"

#include <string.h>

nmo_status_t flow_core_status(nmo_flow_report_t *report, nemoflow_status_t status,
                               const nemoflow_diagnostic_t *diagnostic)
{
    static const nmo_status_t codes[] = {
        [NEMOFLOW_OK] = NMO_OK,
        [NEMOFLOW_INVALID_ARGUMENT] = NMO_ERR_INVALID_ARGUMENT,
        [NEMOFLOW_OUT_OF_MEMORY] = NMO_ERR_NOMEM,
        [NEMOFLOW_INVALID_SOURCE] = NMO_ERR_VALIDATION_FAILED,
        [NEMOFLOW_UNSUPPORTED] = NMO_ERR_NOT_SUPPORTED,
        [NEMOFLOW_SOURCE_UNAVAILABLE] = NMO_ERR_CANT_READ_FILE,
    };
    nmo_status_t code = codes[status];
    if (code != NMO_OK && diagnostic->detail[0]) {
        if (report) {
            report->line = diagnostic->line;
            report->column = diagnostic->column;
        }
        return flow_error(report, code, "%s", diagnostic->detail);
    }
    return code;
}

yyjson_mut_doc *flow_source_parse(const char *source, size_t size, nmo_flow_report_t *report)
{
    nemoflow_diagnostic_t diagnostic = {0};
    yyjson_mut_doc *doc = flow_core_parse(source, size, &diagnostic);
    if (!doc)
        flow_core_status(report, diagnostic.status, &diagnostic);
    return doc;
}

nmo_status_t flow_source_print(yyjson_mut_doc *doc, char **out, size_t *size)
{
    const nemoflow_diagnostic_t diagnostic = {0};
    return flow_core_status(NULL, flow_core_print(doc, out, size), &diagnostic);
}

nmo_status_t nmo_flow_format(const char *source, size_t size, char **out, size_t *out_size,
                             nmo_flow_report_t *report)
{
    if (!out)
        return NMO_ERR_INVALID_ARGUMENT;
    if (report)
        memset(report, 0, sizeof(*report));
    nemoflow_diagnostic_t diagnostic = {0};
    nemoflow_status_t status = nemoflow_format(source, size, out, out_size, &diagnostic);
    return flow_core_status(report, status, &diagnostic);
}

nmo_status_t flow_source_names_valid(yyjson_mut_doc *doc, nmo_flow_report_t *report)
{
    nemoflow_diagnostic_t diagnostic = {0};
    nemoflow_status_t status = flow_core_names_valid(doc, &diagnostic);
    return flow_core_status(report, status, &diagnostic);
}

static const void *find_native(void *user, const char *name)
{
    return flow_native_find(user, name);
}

static yyjson_mut_val *native_body(void *user, yyjson_mut_doc *doc, const void *prototype,
                                    nemoflow_diagnostic_t *diagnostic)
{
    nmo_flow_report_t report = {0};
    yyjson_mut_val *body = flow_native_body(user, doc, prototype, &report);
    if (!body && report.detail[0])
        flow_core_error(diagnostic, NEMOFLOW_INVALID_SOURCE, "%s", report.detail);
    return body;
}

nmo_status_t flow_source_expand(nmo_context_t *ctx, const flow_sources_t *sources,
                                 yyjson_mut_doc **out, nmo_flow_report_t *report)
{
    const flow_frontend_catalog_t catalog = {
        .user = ctx, .find = find_native, .body = native_body,
    };
    nemoflow_diagnostic_t diagnostic = {0};
    nemoflow_status_t status = flow_core_expand(&catalog, sources, out, &diagnostic);
    return flow_core_status(report, status, &diagnostic);
}
