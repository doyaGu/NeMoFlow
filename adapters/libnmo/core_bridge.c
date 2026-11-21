/* Legacy edit entry points use the standalone language core. */
#include "expand.h"
#include "native.h"
#include "rtl.h"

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
    nmf_ast_t *tree = nmf_core_parse_tree(source, size, &diagnostic);
    if (!tree)
        nmf_core_status(report, diagnostic.status, &diagnostic);
    return tree;
}

nmf_ast_t *nmf_region_parse(const char *text, nmf_report_t *report)
{
    nmf_diagnostic_t diagnostic = {0};
    nmf_ast_t *tree = nmf_core_parse_elaborated(text, strlen(text), &diagnostic);
    if (!tree)
        nmf_core_status(report, diagnostic.status, &diagnostic);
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
    nmf_status_t status = nmf_format(source, size, out, out_size, &diagnostic);
    return nmf_core_status(report, status, &diagnostic);
}

static const void *find_native(void *user, const char *name)
{
    return nmf_native_find(user, name);
}

/* Give every native node written without a body the ports of its prototype,
 * so that what is built, compared and recorded says all of its structure. */
static nmo_status_t explicit_bodies(nmo_context_t *ctx, nmf_arena_t *arena, nmf_ast_items_t items,
                                    nmf_report_t *report)
{
    for (size_t i = 0; i < items.count; i++) {
        nmf_ast_item_t *v = items.data[i];
        nmf_ast_items_t children;
        if (v->kind == NMF_ITEM_NODE && !v->as.node.exact && v->as.node.prototype) {
            nmf_report_t local = {0};
            nmo_status_t status =
                nmf_native_ports(ctx, v->as.node.prototype, arena, &v->as.node.body, &local);
            if (status != NMO_OK)
                return local.detail[0]
                           ? nmf_error(report, NMO_ERR_VALIDATION_FAILED, "%s", local.detail)
                           : status;
            v->as.node.exact = true;
        } else if (nmf_ast_item_children(v, &children))
            NMO_RETURN_IF_ERROR(explicit_bodies(ctx, arena, children, report));
    }
    return NMO_OK;
}

nmo_status_t nmf_source_elaborate(nmo_context_t *ctx, const nmf_sources_t *sources,
                                   nmf_ast_t **out, nmf_report_t *report)
{
    const nmf_frontend_catalog_t catalog = {.user = ctx, .find = find_native};
    nmf_diagnostics_t diagnostics = {0};
    nmf_diagnostic_t diagnostic = {0};
    nmf_status_t status = NMF_OK;
    *out = nmf_elaborate(&catalog, sources, &diagnostics);
    if (!*out)
        status = nmf_diagnostics_report(&diagnostics, &sources->units[0].tree->source, &diagnostic);
    nmf_diagnostics_release(&diagnostics);
    NMO_RETURN_IF_ERROR(nmf_core_status(report, status, &diagnostic));
    nmf_ast_items_t items;
    nmo_status_t explicit = NMO_OK;
    for (size_t i = 0; explicit == NMO_OK && i < (*out)->root_count; i++)
        if (nmf_ast_root_children((*out)->roots[i], &items))
            explicit = explicit_bodies(ctx, &(*out)->arena, items, report);
    if (explicit != NMO_OK) {
        nmf_ast_destroy(*out);
        *out = NULL;
    }
    return explicit;
}
