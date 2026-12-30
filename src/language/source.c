/* Source text to a syntax tree with one reported diagnostic, and back to
 * canonical text. */
#include "ast.h"
#include "catalog_header.h"
#include "frontend.h"
#include "static.h"

#include <string.h>

/* Match the generated declaration preamble independently of line endings. */
static bool catalog_current(nmf_source_t source)
{
    if (source.size < sizeof(NMF_CATALOG_MARKER) - 1 ||
        memcmp(source.text, NMF_CATALOG_MARKER, sizeof(NMF_CATALOG_MARKER) - 1))
        return true;
    const char *line = source.text, *end = line + source.size;
    for (int i = 0; i < 2; ++i) {
        const char *lf = memchr(line, '\n', (size_t)(end - line));
        if (!lf)
            return false;
        line = lf + 1;
    }
    size_t n = sizeof(NMF_CATALOG_REVISION) - 1;
    return (size_t)(end - line) > n && !memcmp(line, NMF_CATALOG_REVISION, n) &&
           (line[n] == '\n' || (line[n] == '\r' && line + n + 1 < end && line[n + 1] == '\n'));
}

/* Parse into a syntax tree and report the first diagnostic on failure. */
static nmf_status_t read_tree(nmf_source_t source, nmf_ast_t **out, nmf_diagnostic_t *report, bool physical)
{
    *out = NULL;
    if (!source.text)
        return nmf_core_error(report, NMF_INVALID_ARGUMENT, "E_FLOW_SOURCE: expected source text");
    if (!catalog_current(source))
        return nmf_core_error(report, NMF_INVALID_SOURCE,
                              "E_FLOW_LIBRARY: expected NeMoFlow " NMF_LANGUAGE_REVISION " declarations");
    nmf_diagnostics_t diagnostics = {.quiet = !report};
    const char *nul = memchr(source.text, 0, source.size);
    if (nul) {
        size_t at = (size_t)(nul - source.text);
        nmf_diagnostics_add(&diagnostics, NMF_DIAGNOSTIC_SYNTAX, NULL, (nmf_span_t){at, at + 1},
                             "The source contains a NUL byte");
    } else
        *out = nmf_syntax_parse(source, &diagnostics, physical);
    nmf_status_t status = *out ? NMF_OK : nmf_diagnostics_report(&diagnostics, &source, report);
    nmf_diagnostics_release(&diagnostics);
    return status;
}
nmf_status_t nmf_syntax_read(nmf_source_t source, nmf_ast_t **out, nmf_diagnostic_t *report)
{
    return read_tree(source, out, report, false);
}

nmf_status_t nmf_region_syntax(const char *text, size_t size, nmf_ast_t **out, nmf_diagnostic_t *report)
{
    return read_tree((nmf_source_t){NULL, text, size}, out, report, true);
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
static bool edit_item(nmf_item_kind_t kind)
{
    switch (kind) {
    case NMF_ITEM_REF:
    case NMF_ITEM_DELETE:
    case NMF_ITEM_DELETE_REGION:
    case NMF_ITEM_REPLACE:
    case NMF_ITEM_GENERATE:
    case NMF_ITEM_GRAPH:
    case NMF_ITEM_NODE:
    case NMF_ITEM_CONST:
    case NMF_ITEM_FLOW:
    case NMF_ITEM_ACTIVATION:
        return true;
    default:
        return false;
    }
}

static bool reference_type(const nmf_ast_item_t *v, nmf_diagnostics_t *d)
{
    nmf_text_t kind = v->as.ref.object.text;
    bool asserted = v->as.ref.type.count || v->as.ref.prototype_guid;
    bool bare = nmf_text_is(kind, "graph") || nmf_text_is(kind, "edge");
    if (asserted != bare)
        return true;
    nmf_diagnostics_add(d, NMF_DIAGNOSTIC_STATIC, v->origin, v->span,
                        bare ? "A saved %s reference cannot assert a type"
                             : "A saved %s reference requires an asserted type", kind.data);
    return false;
}

static bool placement(nmf_ast_items_t items, const char *body, bool overlay, nmf_diagnostics_t *d)
{
    for (size_t i = 0; i < items.count; i++) {
        const nmf_ast_item_t *v = items.data[i];
        const char *edit = NULL;
        switch (v->kind) {
        case NMF_ITEM_REF: edit = "ref"; break;
        case NMF_ITEM_DELETE: edit = "delete"; break;
        case NMF_ITEM_DELETE_REGION: edit = "delete region"; break;
        case NMF_ITEM_REPLACE: edit = "replace"; break;
        case NMF_ITEM_EXPOSE:
            if (overlay && !body) {
                nmf_diagnostics_add(d, NMF_DIAGNOSTIC_STATIC, v->origin, v->span,
                                     "Expose a child parameter inside a new graph in an overlay");
                return false;
            }
            break;
        case NMF_ITEM_PULSE:
            if (overlay && !body) {
                nmf_diagnostics_add(d, NMF_DIAGNOSTIC_STATIC, v->origin, v->span,
                                     "Declare an internal pulse inside a new graph in an overlay");
                return false;
            }
            break;
        case NMF_ITEM_WIRE:
            if (overlay && !body) {
                nmf_diagnostics_add(d, NMF_DIAGNOSTIC_STATIC, v->origin, v->span,
                                     "Declare a wire inside a new graph in an overlay");
                return false;
            }
            break;
        case NMF_ITEM_GENERATE:
            if (!placement(v->as.generate.items, body, overlay, d))
                return false;
            break;
        case NMF_ITEM_GRAPH:
            if (!placement(v->as.graph.items, "a graph body", overlay, d))
                return false;
            break;
        case NMF_ITEM_FSM:
            if (!placement(v->as.fsm.items, "an fsm body", overlay, d))
                return false;
            break;
        case NMF_ITEM_STATE:
            if (!placement(v->as.graph.items, "a state body", overlay, d))
                return false;
            break;
        case NMF_ITEM_DECLARATION:
            if (v->as.definition->kind == NMF_ROOT_BLOCK && !v->as.definition->as.block.external &&
                !placement(v->as.definition->as.block.items, "a block body", overlay, d))
                return false;
            break;
        default:
            break;
        }
        if (overlay && !body && !edit_item(v->kind)) {
            nmf_diagnostics_add(d, NMF_DIAGNOSTIC_STATIC, v->origin, v->span,
                                "This declaration is not allowed at the overlay edit level");
            return false;
        }
        if (overlay && !body && v->kind == NMF_ITEM_REF && !reference_type(v, d))
            return false;
        if (v->kind == NMF_ITEM_PORT && !v->as.port.name.text.size) {
            nmf_diagnostics_add(d, NMF_DIAGNOSTIC_STATIC, v->origin, v->span,
                                "A graph slot name cannot be empty");
            return false;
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

/* Anchored records go straight from source reading to the adapter, even
 * when no script needs elaboration. Fold only expression fields. Untouched
 * saved words (including uint32, GUIDs and byte strings) stay exact. */
typedef struct {
    nmf_static_t st;
    nmf_static_scope_t constants;
    nmf_ast_t *tree;
} saved_fields_t;

static void saved_field(saved_fields_t *s, nmf_ast_value_t **field)
{
    nmf_ast_value_t *v = *field;
    if (!v || s->st.failed)
        return;
    if (v->kind == NMF_VALUE_ARRAY) {
        for (size_t i = 0; i < v->as.array.count; ++i)
            saved_field(s, &v->as.array.items[i]);
    } else if (v->kind == NMF_VALUE_RECORD) {
        if (v->record_base) {
            if (s->tree) {
                for (size_t i = 0; i < s->tree->root_count; ++i) {
                    const nmf_ast_root_t *r = s->tree->roots[i];
                    if (r->kind == NMF_ROOT_CONST &&
                        !nmf_static_define(&s->st, &s->constants, r->name, r->as.constant.type,
                                           r->as.constant.value))
                        return;
                }
                s->tree = NULL;
            }
            nmf_ast_expr_t carrier = {.kind = NMF_EXPR_VALUE, .span = v->span, .as.value = v};
            const nmf_ast_expr_t *x = nmf_static_eval(&s->st, &s->constants, &carrier, 0);
            if (x && x->kind == NMF_EXPR_VALUE)
                *field = x->as.value;
            return;
        }
        for (size_t i = 0; i < v->as.record.count; ++i)
            saved_field(s, &v->as.record.fields[i].value);
    } else if (v->kind == NMF_VALUE_EXPRESSION) {
        if (s->tree) {
            for (size_t i = 0; i < s->tree->root_count; ++i) {
                const nmf_ast_root_t *r = s->tree->roots[i];
                if (r->kind == NMF_ROOT_CONST &&
                    !nmf_static_define(&s->st, &s->constants, r->name, r->as.constant.type,
                                       r->as.constant.value))
                    return;
            }
            s->tree = NULL;
        }
        const nmf_ast_expr_t *x = nmf_static_eval(&s->st, &s->constants, v->as.expression, 0);
        if (x && x->kind == NMF_EXPR_VALUE)
            *field = x->as.value;
        else if (x)
            nmf_static_fail(&s->st, v->span, "A saved field must evaluate to a literal");
    }
}

static void saved_records(saved_fields_t *s, nmf_ast_record_t *records, size_t count)
{
    for (size_t i = 0; i < count && !s->st.failed; ++i) {
        nmf_ast_item_t *item = records[i].item;
        if (item && item->kind == NMF_ITEM_GRAPH) {
            if (records[i].region_lift) {
                if (!placement(item->as.graph.items, "a graph body", false, s->st.diagnostics))
                    s->st.failed = true;
            } else
                saved_records(s, item->as.graph.records, item->as.graph.record_count);
        }
        saved_field(s, &records[i].data);
    }
}

nmf_status_t nmf_source_read(nmf_source_t source, nmf_ast_t **out, nmf_diagnostic_t *report)
{
    nmf_status_t status = nmf_syntax_read(source, out, report);
    if (status != NMF_OK)
        return status;
    nmf_ast_t *ast = *out;
    nmf_diagnostics_t diagnostics = {.quiet = !report};
    saved_fields_t fields = {.tree = ast, .st = {.arena = &ast->arena, .source = &ast->source,
                                                 .diagnostics = &diagnostics}};
    for (size_t i = 0; i < ast->root_count; i++) {
        nmf_ast_root_t *root = ast->roots[i];
        if (root->kind == NMF_ROOT_EXACT_SCRIPT)
            saved_records(&fields, root->as.script.records, root->as.script.record_count);
        else if (root->kind == NMF_ROOT_EXACT_DOCUMENT)
            saved_records(&fields, root->as.document.records, root->as.document.record_count);
        else if (root->kind == NMF_ROOT_EXACT_OBJECT)
            saved_field(&fields, &root->as.object.fields);
        const char *body = root->kind == NMF_ROOT_SCRIPT ? "a script body"
                           : root->kind == NMF_ROOT_BLOCK ? "a block body"
                                                         : NULL;
        nmf_ast_items_t items;
        if (root->kind == NMF_ROOT_BLOCK && root->as.block.external)
            continue; /* Native labels may be empty and selected by ordinal. */
        if (fields.st.failed || (nmf_ast_root_children(root, &items) &&
            !placement(items, body, root->kind == NMF_ROOT_OVERLAY, &diagnostics))) {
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
