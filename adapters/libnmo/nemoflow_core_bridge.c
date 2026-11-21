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

flow_ast_t *flow_source_parse(const char *source, size_t size, nmo_flow_report_t *report)
{
    nemoflow_diagnostic_t diagnostic = {0};
    flow_ast_t *tree = flow_core_parse_tree(source, size, &diagnostic);
    if (!tree)
        flow_core_status(report, diagnostic.status, &diagnostic);
    return tree;
}

flow_ast_t *flow_region_parse(const char *text, nmo_flow_report_t *report)
{
    nemoflow_diagnostic_t diagnostic = {0};
    flow_ast_t *tree = flow_core_parse_elaborated(text, strlen(text), &diagnostic);
    if (!tree)
        flow_core_status(report, diagnostic.status, &diagnostic);
    return tree;
}

nmo_status_t flow_source_print(const flow_ast_t *tree, char **out, size_t *size)
{
    const nemoflow_diagnostic_t diagnostic = {0};
    return flow_core_status(NULL, flow_ast_print(tree, out, size), &diagnostic);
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

static const void *find_native(void *user, const char *name)
{
    return flow_native_find(user, name);
}

/* Give every native node written without a body the ports of its prototype,
 * so that what is built, compared and recorded says all of its structure. */
static nmo_status_t explicit_bodies(nmo_context_t *ctx, flow_arena_t *arena, flow_ast_items_t items,
                                    nmo_flow_report_t *report)
{
    for (size_t i = 0; i < items.count; i++) {
        flow_ast_item_t *v = items.data[i];
        flow_ast_items_t children;
        if (v->kind == FLOW_ITEM_NODE && !v->as.node.exact && v->as.node.prototype) {
            nmo_flow_report_t local = {0};
            nmo_status_t status =
                flow_native_ports(ctx, v->as.node.prototype, arena, &v->as.node.body, &local);
            if (status != NMO_OK)
                return local.detail[0]
                           ? flow_error(report, NMO_ERR_VALIDATION_FAILED, "%s", local.detail)
                           : status;
            v->as.node.exact = true;
        } else if (flow_ast_item_children(v, &children))
            NMO_RETURN_IF_ERROR(explicit_bodies(ctx, arena, children, report));
    }
    return NMO_OK;
}

nmo_status_t flow_source_elaborate(nmo_context_t *ctx, const flow_sources_t *sources,
                                   flow_ast_t **out, nmo_flow_report_t *report)
{
    const flow_frontend_catalog_t catalog = {.user = ctx, .find = find_native};
    flow_diagnostics_t diagnostics = {0};
    nemoflow_diagnostic_t diagnostic = {0};
    nemoflow_status_t status = NEMOFLOW_OK;
    *out = flow_elaborate(&catalog, sources, &diagnostics);
    if (!*out)
        status = flow_diagnostics_report(&diagnostics, &sources->units[0].tree->source, &diagnostic);
    flow_diagnostics_release(&diagnostics);
    NMO_RETURN_IF_ERROR(flow_core_status(report, status, &diagnostic));
    flow_ast_items_t items;
    nmo_status_t explicit = NMO_OK;
    for (size_t i = 0; explicit == NMO_OK && i < (*out)->root_count; i++)
        if (flow_ast_root_children((*out)->roots[i], &items))
            explicit = explicit_bodies(ctx, &(*out)->arena, items, report);
    if (explicit != NMO_OK) {
        flow_ast_destroy(*out);
        *out = NULL;
    }
    return explicit;
}
