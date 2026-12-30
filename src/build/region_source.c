/* The source kept in a region ledger is already structurally elaborated.
 * When its behavior depends on source operations, close just the selected
 * overloads here, before the original files and their scopes go away. */
#include "region_source.h"

#include "../language/expression.h"
#include "../behavior/model.h"
#include "../language/operation.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct definition {
    const void *key; /* The selected overload, not the spelling of its name. */
    nmf_ast_root_t root;
    struct definition *next;
} definition_t;

typedef struct call {
    const void *key; /* The written expression. */
    const char *name;
} call_t;

typedef struct closure {
    nmf_arena_t arena;
    nmf_set_t definitions, calls;
    definition_t *first, *last;
    size_t count;
} closure_t;

static bool same_key(const void *a, const void *b)
{
    const void *x, *y;
    memcpy(&x, a, sizeof(x));
    memcpy(&y, b, sizeof(y));
    return x == y;
}

static nmf_ast_name_t name(const char *text)
{
    return (nmf_ast_name_t){.text = {text, strlen(text)}};
}

static void private_name(char out[40], size_t index)
{
    snprintf(out, 40, "NmfRegionOp%zu", index);
}

static nmf_ast_type_ref_t primitive(nmf_guid_t guid)
{
    static const char *const names[] = {"int", "bool", "time", "vec3"};
    nmf_type_t type = nmf_expression_type(guid);
    return (nmf_ast_type_ref_t){.name = type <= NMF_TYPE_VEC3 ? name(names[type])
                                                           : (nmf_ast_name_t){0}};
}

static nmf_ast_name_t close_definition(closure_t *, const nmf_operation_context_t *,
                                        const nmf_source_overload_t *);

static bool closed_call(nmf_ast_expr_t *out, nmf_ast_postfix_t *postfix,
                        const nmf_ast_expr_t *written, nmf_ast_name_t callee)
{
    if (!callee.text.data)
        return false;
    *out = *written;
    *postfix = written->as.path.postfix[written->as.path.count - 1];
    out->as.path.name = callee;
    out->as.path.postfix = postfix;
    out->as.path.count = 1;
    return true;
}

/* Copy a checked pure expression. Its only free names can be evaluated
 * file constants and calls with already-bound targets. Do not substitute
 * actual arguments for formals or fold runtime arithmetic. */
static nmf_ast_expr_t *close_body(closure_t *c, const nmf_operation_context_t *ops,
                                 const nmf_source_overload_t *f, nmf_ast_expr_t *e)
{
    if (c->arena.failed)
        return NULL;
    if (e->kind == NMF_EXPR_VALUE)
        return e;
    if (e->kind == NMF_EXPR_PATH && !e->as.path.count) {
        for (size_t i = 0; i < f->syntax->parameter_count; i++)
            if (nmf_text_equal(e->as.path.name.text, f->syntax->parameters[i].name.text))
                return e;
        const nmf_static_binding_t *constant =
            nmf_static_find(&ops->globals[f->declaration->unit], e->as.path.name.text);
        return constant ? (nmf_ast_expr_t *)constant->value : NULL;
    }
    nmf_ast_expr_t *out = nmf_arena_alloc(&c->arena, sizeof(*out));
    if (!out)
        return NULL;
    *out = *e;
    switch (e->kind) {
    case NMF_EXPR_PATH: {
        const nmf_source_overload_t *selected = nmf_operation_bound_call(&ops->definitions, e);
        if (!selected)
            return e; /* The checked vec3 literal constructor. */
        nmf_ast_name_t callee = close_definition(c, ops, selected);
        nmf_ast_postfix_t *step = nmf_arena_alloc(&c->arena, sizeof(*step));
        if (!step || !closed_call(out, step, e, callee))
            return NULL;
        nmf_ast_arguments_t args = step->as.call;
        if (args.count) {
            step->as.call.items = nmf_arena_alloc(&c->arena, args.count * sizeof(*args.items));
            if (!step->as.call.items)
                return NULL;
            for (size_t i = 0; i < args.count; i++) {
                step->as.call.items[i] = args.items[i];
                step->as.call.items[i].value = close_body(c, ops, f, args.items[i].value);
                if (!step->as.call.items[i].value)
                    return NULL;
            }
        }
        return out;
    }
    case NMF_EXPR_UNARY:
        out->as.unary.operand = close_body(c, ops, f, e->as.unary.operand);
        return out->as.unary.operand ? out : NULL;
    case NMF_EXPR_BINARY:
        out->as.binary.left = close_body(c, ops, f, e->as.binary.left);
        out->as.binary.right = close_body(c, ops, f, e->as.binary.right);
        return out->as.binary.left && out->as.binary.right ? out : NULL;
    case NMF_EXPR_CONDITIONAL:
        out->as.conditional.condition = close_body(c, ops, f, e->as.conditional.condition);
        out->as.conditional.then = close_body(c, ops, f, e->as.conditional.then);
        out->as.conditional.otherwise = close_body(c, ops, f, e->as.conditional.otherwise);
        return out->as.conditional.condition && out->as.conditional.then &&
                       out->as.conditional.otherwise ? out : NULL;
    default:
        return NULL; /* Not a form of a checked operation body. */
    }
}

static nmf_ast_name_t close_definition(closure_t *c, const nmf_operation_context_t *ops,
                                        const nmf_source_overload_t *f)
{
    const definition_t key = {.key = f};
    uint64_t hash = nmf_hash_pointer(f);
    const definition_t *known = nmf_set_find(&c->definitions, hash, &key);
    if (known)
        return known->root.name;
    definition_t *d = nmf_arena_alloc(&c->arena, sizeof(*d));
    nmf_ast_overload_t *overload = nmf_arena_alloc(&c->arena, sizeof(*overload));
    char *label = nmf_arena_alloc(&c->arena, 40);
    if (!d || !overload || !label)
        return (nmf_ast_name_t){0};
    private_name(label, ++c->count);
    d->key = f;
    d->root = (nmf_ast_root_t){.kind = NMF_ROOT_OPERATION_DEFINITION, .name = name(label)};
    d->root.as.operation_definition.overloads = overload;
    d->root.as.operation_definition.count = 1;
    if (!nmf_set_add(&c->definitions, hash, d))
        return (nmf_ast_name_t){0};
    if (c->last)
        c->last->next = d;
    else
        c->first = d;
    c->last = d;
    overload->result = primitive(f->result->guid);
    size_t count = overload->parameter_count = f->syntax->parameter_count;
    if (count) {
        overload->parameters = nmf_arena_alloc(&c->arena, count * sizeof(*overload->parameters));
        if (!overload->parameters)
            return (nmf_ast_name_t){0};
        for (size_t i = 0; i < count; i++) {
            nmf_ast_type_ref_t type = primitive(f->inputs[i]->guid);
            if (!type.name.text.data)
                return (nmf_ast_name_t){0};
            overload->parameters[i] = (nmf_ast_formal_t){f->syntax->parameters[i].name, type};
        }
    }
    overload->body = close_body(c, ops, f, f->syntax->body);
    return overload->body && overload->result.name.text.data ? d->root.name : (nmf_ast_name_t){0};
}

static bool record_call(void *user, const nmf_ast_expr_t *e, const nmf_operation_context_t *ops,
                        const nmf_source_overload_t *selected)
{
    closure_t *c = user;
    nmf_ast_name_t callee = close_definition(c, ops, selected);
    call_t *call = nmf_arena_alloc(&c->arena, sizeof(*call));
    if (!call || !callee.text.data)
        return false;
    *call = (call_t){e, callee.text.data};
    return nmf_set_add(&c->calls, nmf_hash_pointer(e), call) != NULL;
}

static const char *spelled_call(void *user, const nmf_ast_expr_t *e)
{
    const closure_t *c = user;
    const call_t key = {.key = e};
    const call_t *call = nmf_set_find(&c->calls, nmf_hash_pointer(e), &key);
    return call ? call->name : NULL;
}

static bool record_bindings(closure_t *c, nmf_ast_items_t items, const nmf_source_t *origin,
                            nmf_diagnostics_t *diagnostics)
{
    const nmf_source_t *source = nmf_ast_items_origin(items, origin);
    if (nmf_ast_behavior_items(items)) {
        const nmf_behavior_bindings_t bindings = {c, record_call};
        nmf_behavior_t *behavior = nmf_behavior_check_bindings(items, source, &bindings, diagnostics);
        if (!behavior)
            return false;
        nmf_behavior_destroy(behavior);
    }
    for (size_t i = 0; i < items.count; i++) {
        const nmf_ast_item_t *v = items.data[i];
        if (v->kind == NMF_ITEM_GRAPH &&
            !record_bindings(c, v->as.graph.items, v->origin ? v->origin : source, diagnostics))
            return false;
    }
    return true;
}

nmf_status_t nmf_region_source_write(const nmf_ast_root_t *overlay, char **out, nmf_diagnostic_t *d)
{
    *out = NULL;
    closure_t c = {0};
    nmf_ast_root_t normalized = *overlay;
    nmf_status_t status = nmf_structure_ledger_defaults(&c.arena, overlay->as.overlay.items,
                                                         &normalized.as.overlay.items, d);
    nmf_ast_root_t *root = &normalized;
    nmf_ast_t tree = {.physical_routes = true, .roots = &root, .root_count = 1};
    nmf_ast_items_t items = normalized.as.overlay.items;
    if (status != NMF_OK || !nmf_operation_items_call_source(items)) {
        if (status == NMF_OK)
            status = nmf_ast_print_structure(&tree, out, NULL);
        nmf_arena_release(&c.arena);
        return status;
    }

    c.definitions = c.calls = (nmf_set_t){.arena = &c.arena, .same = same_key};
    nmf_diagnostics_t diagnostics = {.quiet = !d};
    if (!record_bindings(&c, items, overlay->origin, &diagnostics))
        status = nmf_diagnostics_report(&diagnostics, overlay->origin, d);
    else {
        tree.root_count = c.count + 1;
        tree.roots = nmf_arena_alloc(&c.arena, tree.root_count * sizeof(*tree.roots));
        if (!tree.roots)
            status = NMF_OUT_OF_MEMORY;
        else {
            tree.roots[0] = root;
            size_t i = 1;
            for (definition_t *f = c.first; f; f = f->next)
                tree.roots[i++] = &f->root;
            status = nmf_ast_print_bound_calls(&tree, spelled_call, &c, out);
        }
    }
    nmf_diagnostics_release(&diagnostics);
    nmf_arena_release(&c.arena);
    return status;
}

/* ---- Reopen a region without loading the author's files ----------------- */

static bool private_definitions(const nmf_ast_t *region)
{
    if (region->roots[0]->kind != NMF_ROOT_OVERLAY)
        return false;
    for (size_t i = 1; i < region->root_count; i++) {
        const nmf_ast_root_t *f = region->roots[i];
        char label[40];
        private_name(label, i);
        if (f->kind != NMF_ROOT_OPERATION_DEFINITION || !nmf_text_is(f->name.text, label) ||
            f->as.operation_definition.count != 1)
            return false;
    }
    return true;
}

/* Only behavior items need a scope. Keep the other declarations and their
 * order as the structural expander left them. */
static nmf_ast_items_t with_operations(nmf_static_t *st, nmf_ast_items_t items,
                                       const nmf_operation_context_t *ops, size_t scope)
{
    nmf_ast_item_t **out = nmf_static_alloc(st, (items.count + 1) * sizeof(*out));
    for (size_t i = 0; out && i < items.count && !st->failed; i++) {
        nmf_ast_item_t *v = items.data[i];
        out[i] = v;
        switch (v->kind) {
        case NMF_ITEM_HANDLER:
        case NMF_ITEM_TIMER:
        case NMF_ITEM_ENTER:
        case NMF_ITEM_EXIT:
        case NMF_ITEM_FSM:
        case NMF_ITEM_STATE:
        case NMF_ITEM_GRAPH: {
            nmf_ast_item_t *copy = nmf_static_alloc(st, sizeof(*copy));
            if (!copy)
                break;
            *copy = *v;
            out[i] = copy;
            if (v->kind == NMF_ITEM_STATE || v->kind == NMF_ITEM_GRAPH)
                copy->as.graph.items = with_operations(st, v->as.graph.items, ops, scope);
            else if (v->kind == NMF_ITEM_FSM)
                copy->as.fsm.items = with_operations(st, v->as.fsm.items, ops, scope);
            else {
                copy->operations = ops;
                copy->operation_scope = scope;
            }
            break;
        }
        default:
            break;
        }
    }
    return (nmf_ast_items_t){out, items.count};
}

nmf_status_t nmf_region_source_declare(nmf_structure_t *s, const nmf_objects_t *objects,
                                      const nmf_ast_t *region, nmf_diagnostic_t *d)
{
    if (region->root_count <= 1)
        return nmf_structure_declare_region(s, objects, region, d);
    if (!private_definitions(region))
        return nmf_core_error(d, NMF_INVALID_SOURCE, "E_FLOW_MAP: invalid region operation closure");
    nmf_sources_t sources = {.count = 1, .units[0].tree = (nmf_ast_t *)region};
    nmf_status_t status = nmf_sources_standard(&sources, s->prototypes.libraries, d);
    nmf_arena_t arena = {0};
    nmf_diagnostics_t diagnostics = {.quiet = !d};
    nmf_static_t st = {.arena = &arena, .diagnostics = &diagnostics, .source = &region->source};
    if (status == NMF_OK) {
        nmf_operation_context_t ops = {.sources = &sources};
        nmf_extern_operations_t external = {0};
        ops.globals = nmf_static_alloc(&st, NMF_SOURCE_UNITS * sizeof(*ops.globals));
        if (!ops.globals || !nmf_scopes_build(&ops.scopes, &st, &sources) ||
            !nmf_extern_types_declare(&st, &sources, &ops.scopes, &ops.types) ||
            !nmf_operations_declare(&st, &sources, &ops.scopes, &ops.types, &external,
                                    &ops.definitions) ||
            !nmf_operation_bodies_check(&st, &sources, &ops.scopes, &ops.types, &ops.definitions,
                                        ops.globals)) {
            status = nmf_diagnostics_report(&diagnostics, &region->source, d);
        } else {
            nmf_ast_root_t overlay = *region->roots[0];
            st.source = &region->source;
            overlay.as.overlay.items = with_operations(&st, overlay.as.overlay.items, &ops,
                                                         nmf_scopes_top_of(&ops.scopes, 0));
            nmf_ast_root_t *roots[] = {&overlay};
            const nmf_ast_t view = {.roots = roots, .root_count = 1, .source = region->source};
            status = st.failed ? nmf_diagnostics_report(&diagnostics, &region->source, d)
                               : nmf_structure_declare_region(s, objects, &view, d);
        }
    }
    nmf_diagnostics_release(&diagnostics);
    nmf_arena_release(&arena);
    sources.units[0].tree = NULL; /* Borrowed; only the standard unit was loaded here. */
    nmf_sources_dispose(&sources);
    return status;
}
