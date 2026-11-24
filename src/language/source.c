/* Source text to a syntax tree with one reported diagnostic, and back to
 * canonical text. */
#include "ast.h"
#include "frontend.h"

#include <string.h>

/* Parse into a syntax tree and report the first diagnostic on failure. */
nmf_status_t nmf_syntax_read(nmf_source_t source, nmf_ast_t **out, nmf_diagnostic_t *report)
{
    *out = NULL;
    if (!source.text)
        return nmf_core_error(report, NMF_INVALID_ARGUMENT, "E_FLOW_SOURCE: expected source text");
    nmf_diagnostics_t diagnostics = {.quiet = !report};
    const char *nul = memchr(source.text, 0, source.size);
    if (nul) {
        size_t at = (size_t)(nul - source.text);
        nmf_diagnostics_add(&diagnostics, NMF_DIAGNOSTIC_SYNTAX, NULL, (nmf_span_t){at, at + 1},
                             "The source contains a NUL byte");
    } else
        *out = nmf_syntax_parse(source, &diagnostics);
    nmf_status_t status = *out ? NMF_OK : nmf_diagnostics_report(&diagnostics, &source, report);
    nmf_diagnostics_release(&diagnostics);
    return status;
}
nmf_status_t nmf_ast_parse(const char *text, size_t size, nmf_ast_t **out,
                           nmf_diagnostic_t *diagnostic)
{
    nmf_diagnostic_release(diagnostic);
    if (!out)
        return nmf_core_error(diagnostic, NMF_INVALID_ARGUMENT, "E_FLOW_SOURCE: expected a tree output");
    return nmf_syntax_read((nmf_source_t){NULL, text, size}, out, diagnostic);
}
/* The edit layer is the overlay body and its generators. A new graph or
 * block describes its contents; nesting it in an overlay does not make
 * those contents an edit of the base. Check before expanding any generator. */
static bool edit_placement(nmf_ast_items_t items, const char *body, nmf_diagnostics_t *d)
{
    for (size_t i = 0; i < items.count; i++) {
        const nmf_ast_item_t *v = items.data[i];
        const char *edit = NULL;
        switch (v->kind) {
        case NMF_ITEM_REF: edit = "ref"; break;
        case NMF_ITEM_DELETE: edit = "delete"; break;
        case NMF_ITEM_DELETE_REGION: edit = "delete region"; break;
        case NMF_ITEM_REPLACE: edit = "replace"; break;
        case NMF_ITEM_GENERATE:
            if (!edit_placement(v->as.generate.items, body, d))
                return false;
            break;
        case NMF_ITEM_GRAPH:
            if (!edit_placement(v->as.graph.items, "a graph body", d))
                return false;
            break;
        case NMF_ITEM_FSM:
            if (!edit_placement(v->as.fsm.items, "an fsm body", d))
                return false;
            break;
        case NMF_ITEM_STATE:
            if (!edit_placement(v->as.graph.items, "a state body", d))
                return false;
            break;
        case NMF_ITEM_DECLARATION:
            if (v->as.definition->kind == NMF_ROOT_BLOCK &&
                !edit_placement(v->as.definition->as.block.items, "a block body", d))
                return false;
            break;
        default:
            break;
        }
        if (edit && body) {
            nmf_diagnostics_add(d, NMF_DIAGNOSTIC_STATIC, v->origin, v->span,
                                 "'%s' is not allowed in %s; edit the base in an overlay", edit,
                                 body);
            return false;
        }
    }
    return true;
}

nmf_status_t nmf_source_read(nmf_source_t source, nmf_ast_t **out, nmf_diagnostic_t *report)
{
    nmf_status_t status = nmf_syntax_read(source, out, report);
    if (status != NMF_OK)
        return status;
    nmf_ast_t *ast = *out;
    nmf_diagnostics_t diagnostics = {.quiet = !report};
    for (size_t i = 0; i < ast->root_count; i++) {
        const nmf_ast_root_t *root = ast->roots[i];
        const char *body = root->kind == NMF_ROOT_SCRIPT ? "a script body"
                           : root->kind == NMF_ROOT_BLOCK ? "a block body"
                                                         : NULL;
        nmf_ast_items_t items;
        if (nmf_ast_root_children(root, &items) && !edit_placement(items, body, &diagnostics)) {
            status = nmf_diagnostics_report(&diagnostics, &source, report);
            nmf_ast_destroy(ast);
            *out = NULL;
            break;
        }
    }
    nmf_diagnostics_release(&diagnostics);
    return status;
}

nmf_status_t nmf_core_parse_entry(nmf_sources_t *sources, nmf_source_t source,
                                  const nmf_libraries_t *libraries, nmf_diagnostic_t *report)
{
    nmf_source_unit_t *entry = &sources->units[0];
    sources->count = 1;
    nmf_status_t status = nmf_sources_standard(sources, libraries, report);
    if (status != NMF_OK)
        return status;
    return nmf_source_read(source, &entry->tree, report);
}
nmf_status_t nmf_ast_format(const char *source, size_t size, char **out, size_t *out_size,
                            nmf_diagnostic_t *diagnostic)
{
    nmf_diagnostic_release(diagnostic);
    if (out_size)
        *out_size = 0;
    if (!out)
        return nmf_core_error(diagnostic, NMF_INVALID_ARGUMENT,
                               "E_FLOW_SYNTAX: expected formatted text output");
    *out = NULL;
    nmf_ast_t *ast = NULL;
    nmf_status_t status = nmf_syntax_read((nmf_source_t){NULL, source, size}, &ast, diagnostic);
    if (status != NMF_OK)
        return status;
    status = nmf_ast_print(ast, out, out_size);
    nmf_ast_destroy(ast);
    if (status != NMF_OK)
        return nmf_core_error(diagnostic, status, "E_FLOW_SYNTAX: formatting allocation failed");
    return NMF_OK;
}
